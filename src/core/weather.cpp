#include "weather.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "../external/json.hpp"
#include "../jobs/job_queue.hpp"
#include "../render/logger.hpp"
#include "model.hpp"   // write_file_atomic

namespace fs = std::filesystem;

namespace Foyer {

namespace {

    // Same quoting rule as sysctl.cpp (kept local: that one is static).
    std::string shell_quote(const std::string &s)
    {
        if (s.empty()) return "''";
        bool needs = false;
        for (char c : s)
            if (!std::isalnum((unsigned char) c) && std::strchr("._/-", c) == nullptr) { needs = true; break; }
        if (!needs) return s;
        std::string out = "'";
        for (char c : s) {
            if (c == '\'') out += "'\\''";
            else out += c;
        }
        out += "'";
        return out;
    }

    // curl fetch command (curl + ca-certificates ship with foyer-session).
    std::string curl_cmd(const std::string &url, const std::string &headers = "")
    {
        return "curl -fsS --max-time 12 " + headers + " " + shell_quote(url);
    }

    // NWS asks for an identifying User-Agent; generic/empty ones get refused.
    const char *kNwsUA = "-H 'User-Agent: foyer-os (https://github.com/JuggyMcNutty/foyer-os)' ";

    std::string state_dir()
    {
        if (const char *s = getenv("XDG_STATE_HOME"); s && *s) return (fs::path(s) / "foyer").string();
        if (const char *h = getenv("HOME"); h && *h && std::string(h) != "/")
            return (fs::path(h) / ".local/state/foyer").string();
        return "/tmp/foyer";
    }

    std::string num(double v)
    {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.10g", v);
        return buf;
    }

    // Cache-line safe: no '=', '|', newlines.
    std::string sanitize(const std::string &s)
    {
        std::string o;
        o.reserve(s.size());
        for (char c : s) o += (c == '=' || c == '|' || c == '\n' || c == '\r') ? ' ' : c;
        return o;
    }

    int alert_rank(const std::string &sev)
    {
        if (sev == "Extreme") return 4;
        if (sev == "Severe") return 3;
        if (sev == "Moderate") return 2;
        if (sev == "Minor") return 1;
        return 0;
    }

}  // namespace

// ---- URLs -----------------------------------------------------------------------------

std::string url_encode(const std::string &s)
{
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char) c;
        else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 0xF];
        }
    }
    return o;
}

std::string forecast_url(double lat, double lon, const std::string &units, int days)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4f", lat);
    std::string la = buf;
    std::snprintf(buf, sizeof buf, "%.4f", lon);
    std::string lo = buf;
    if (days < 1) days = 1;
    if (days > 7) days = 7;
    bool f = units == "fahrenheit";
    std::ostringstream u;
    u << "https://api.open-meteo.com/v1/forecast?latitude=" << la << "&longitude=" << lo
      << "&current=temperature_2m,apparent_temperature,weather_code,relative_humidity_2m,wind_speed_10m,is_day"
      << "&daily=weather_code,temperature_2m_max,temperature_2m_min"
      << "&forecast_days=" << days
      << "&timezone=auto"
      << "&temperature_unit=" << (f ? "fahrenheit" : "celsius")
      << "&wind_speed_unit=" << (f ? "mph" : "kmh");
    return u.str();
}

std::string geocode_url(const std::string &query)
{
    return "https://geocoding-api.open-meteo.com/v1/search?name=" + url_encode(query) +
           "&count=8&format=json";
}

std::string alerts_url(double lat, double lon)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4f,%.4f", lat, lon);
    return std::string("https://api.weather.gov/alerts/active?point=") + buf;
}

// ---- WMO codes --------------------------------------------------------------------------

WmoInfo wmo_info(int code, bool day)
{
    const char *sun = "weather-sun", *moon = "weather-moon";
    const char *pday = "weather-partly-day", *pnight = "weather-partly-night";
    switch (code) {
        case 0:  return {day ? "Sunny" : "Clear", day ? sun : moon};
        case 1:  return {day ? "Mostly sunny" : "Mostly clear", day ? pday : pnight};
        case 2:  return {"Partly cloudy", day ? pday : pnight};
        case 3:  return {"Cloudy", "weather-cloud"};
        case 45: case 48: return {"Fog", "weather-fog"};
        case 51: case 53: case 55: return {"Drizzle", "weather-drizzle"};
        case 56: case 57: return {"Freezing drizzle", "weather-drizzle"};
        case 61: return {"Light rain", "weather-rain"};
        case 63: return {"Rain", "weather-rain"};
        case 65: return {"Heavy rain", "weather-rain"};
        case 66: case 67: return {"Freezing rain", "weather-rain"};
        case 71: return {"Light snow", "weather-snow"};
        case 73: return {"Snow", "weather-snow"};
        case 75: return {"Heavy snow", "weather-snow"};
        case 77: return {"Snow grains", "weather-snow"};
        case 80: return {"Light showers", "weather-rain"};
        case 81: return {"Showers", "weather-rain"};
        case 82: return {"Heavy showers", "weather-rain"};
        case 85: case 86: return {"Snow showers", "weather-snow"};
        case 95: return {"Thunderstorm", "weather-thunder"};
        case 96: case 99: return {"Storm with hail", "weather-thunder"};
        default: return {"Cloudy", "weather-cloud"};
    }
}

// ---- parsing ------------------------------------------------------------------------------

std::string GeoPlace::label() const
{
    std::string l = name;
    if (!admin1.empty() && admin1 != name) l += ", " + admin1;
    if (!country_code.empty()) l += ", " + country_code;
    return l;
}

bool parse_forecast(const std::string &text, WeatherSnapshot &out)
{
    auto r = json::parse(text);
    if (!r.ok || !r.root) return false;
    const json::Value *cur = r.root->find("current");
    const json::Value *daily = r.root->find("daily");
    if (!cur || !cur->is_object()) return false;
    const json::Value *t = cur->find("temperature_2m");
    const json::Value *wc = cur->find("weather_code");
    if (!t || !wc) return false;   // not a forecast payload

    WeatherSnapshot s;
    s.valid = true;
    s.temp = t->as_number_or_string();
    s.code = wc->as_int();
    if (const json::Value *a = cur->find("apparent_temperature")) s.apparent = a->as_number_or_string(s.temp);
    if (const json::Value *h = cur->find("relative_humidity_2m")) s.humidity = h->as_int(-1);
    if (const json::Value *w = cur->find("wind_speed_10m")) s.wind = w->as_number_or_string();
    if (const json::Value *d = cur->find("is_day")) s.day = d->as_int(1) != 0;
    if (daily && daily->is_object()) {
        const json::Value *dt = daily->find("time");
        const json::Value *dc = daily->find("weather_code");
        const json::Value *dmax = daily->find("temperature_2m_max");
        const json::Value *dmin = daily->find("temperature_2m_min");
        if (dt && dt->is_array()) {
            for (size_t i = 0; i < dt->size() && s.days.size() < 7; ++i) {
                WeatherDay day;
                day.date = dt->at(i)->as_string();
                if (day.date.size() < 10) continue;
                if (dc) day.code = dc->at(i)->as_int();
                if (dmax) day.max = dmax->at(i)->as_number_or_string();
                if (dmin) day.min = dmin->at(i)->as_number_or_string();
                s.days.push_back(std::move(day));
            }
        }
    }
    s.fetched = (uint64_t) std::time(nullptr);
    out = std::move(s);
    return true;
}

bool parse_geocode(const std::string &text, std::vector<GeoPlace> &out)
{
    out.clear();
    auto r = json::parse(text);
    if (!r.ok || !r.root || !r.root->is_object()) return false;
    const json::Value *res = r.root->find("results");
    if (!res) return true;                       // valid response, no matches
    if (!res->is_array()) return false;
    for (size_t i = 0; i < res->size() && out.size() < 8; ++i) {
        const json::Value *p = res->at(i);
        if (!p || !p->is_object()) continue;
        const json::Value *nm = p->find("name"), *la = p->find("latitude"), *lo = p->find("longitude");
        if (!nm || !la || !lo) continue;
        GeoPlace g;
        g.name = nm->as_string();
        if (g.name.empty()) continue;
        g.latitude = la->as_number_or_string();
        g.longitude = lo->as_number_or_string();
        if (const json::Value *a = p->find("admin1")) g.admin1 = a->as_string();
        if (const json::Value *c = p->find("country")) g.country = c->as_string();
        if (const json::Value *cc = p->find("country_code")) g.country_code = cc->as_string();
        if (const json::Value *tz = p->find("timezone")) g.timezone = tz->as_string();
        if (const json::Value *pp = p->find("population")) g.population = pp->as_int();
        out.push_back(std::move(g));
    }
    return true;
}

bool parse_nws_alerts(const std::string &text, std::vector<WeatherAlert> &out)
{
    out.clear();
    auto r = json::parse(text);
    if (!r.ok || !r.root) return false;
    const json::Value *feats = r.root->find("features");
    if (!feats || !feats->is_array()) return false;   // e.g. the 400 problem JSON
    for (size_t i = 0; i < feats->size(); ++i) {
        const json::Value *f = feats->at(i);
        const json::Value *p = f ? f->find("properties") : nullptr;
        if (!p || !p->is_object()) continue;
        WeatherAlert a;
        if (const json::Value *ev = p->find("event")) a.event = ev->as_string();
        if (const json::Value *sv = p->find("severity")) a.severity = sv->as_string();
        if (const json::Value *ex = p->find("expires")) a.expires = ex->as_string();
        if (a.expires.empty()) {
            if (const json::Value *en = p->find("ends")) a.expires = en->as_string();
        }
        if (a.event.empty()) continue;
        out.push_back(std::move(a));
    }
    // Most severe first; same severity: earliest expiry first.
    std::stable_sort(out.begin(), out.end(), [](const WeatherAlert &x, const WeatherAlert &y) {
        int rx = alert_rank(x.severity), ry = alert_rank(y.severity);
        if (rx != ry) return rx > ry;
        return x.expires < y.expires;
    });
    return true;
}

// ---- cache --------------------------------------------------------------------------------

std::string snapshot_to_cache(const WeatherSnapshot &s)
{
    std::ostringstream o;
    o << "foyer-weather-cache v1\n"
      << "place=" << sanitize(s.place) << "\n"
      << "lat=" << num(s.latitude) << "\n"
      << "lon=" << num(s.longitude) << "\n"
      << "units=" << sanitize(s.units) << "\n"
      << "temp=" << num(s.temp) << "\n"
      << "apparent=" << num(s.apparent) << "\n"
      << "code=" << s.code << "\n"
      << "humidity=" << s.humidity << "\n"
      << "wind=" << num(s.wind) << "\n"
      << "is_day=" << (s.day ? 1 : 0) << "\n"
      << "fetched=" << s.fetched << "\n";
    for (const auto &d : s.days)
        o << "day=" << sanitize(d.date) << "|" << d.code << "|" << num(d.max) << "|" << num(d.min) << "\n";
    for (const auto &a : s.alerts)
        o << "alert=" << sanitize(a.event) << "|" << sanitize(a.severity) << "|" << sanitize(a.expires) << "\n";
    return o.str();
}

bool snapshot_from_cache(const std::string &text, WeatherSnapshot &out)
{
    WeatherSnapshot s;
    bool have_fetch = false;
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line.rfind("foyer-weather-cache", 0) != 0) return false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "place") s.place = v;
        else if (k == "lat") s.latitude = std::strtod(v.c_str(), nullptr);
        else if (k == "lon") s.longitude = std::strtod(v.c_str(), nullptr);
        else if (k == "units") s.units = v.empty() ? "celsius" : v;
        else if (k == "temp") s.temp = std::strtod(v.c_str(), nullptr);
        else if (k == "apparent") s.apparent = std::strtod(v.c_str(), nullptr);
        else if (k == "code") s.code = std::atoi(v.c_str());
        else if (k == "humidity") s.humidity = std::atoi(v.c_str());
        else if (k == "wind") s.wind = std::strtod(v.c_str(), nullptr);
        else if (k == "is_day") s.day = v == "1";
        else if (k == "fetched") { s.fetched = std::strtoull(v.c_str(), nullptr, 10); have_fetch = true; }
        else if (k == "day") {
            // day=DATE|CODE|MAX|MIN
            size_t p1 = v.find('|'), p2 = v.find('|', p1 + 1), p3 = v.find('|', p2 + 1);
            if (p1 == std::string::npos || p2 == std::string::npos || p3 == std::string::npos) continue;
            WeatherDay d;
            d.date = v.substr(0, p1);
            d.code = std::atoi(v.substr(p1 + 1, p2 - p1 - 1).c_str());
            d.max = std::strtod(v.substr(p2 + 1, p3 - p2 - 1).c_str(), nullptr);
            d.min = std::strtod(v.substr(p3 + 1).c_str(), nullptr);
            if (d.date.size() >= 10) s.days.push_back(std::move(d));
        }
        else if (k == "alert") {
            // alert=EVENT|SEVERITY|EXPIRES
            size_t p1 = v.find('|'), p2 = v.find('|', p1 + 1);
            if (p1 == std::string::npos || p2 == std::string::npos) continue;
            WeatherAlert a;
            a.event = v.substr(0, p1);
            a.severity = v.substr(p1 + 1, p2 - p1 - 1);
            a.expires = v.substr(p2 + 1);
            if (!a.event.empty()) s.alerts.push_back(std::move(a));
        }
    }
    if (!have_fetch || s.fetched == 0) return false;
    s.valid = true;
    out = std::move(s);
    return true;
}

std::string weather_age(uint64_t fetched, uint64_t now)
{
    if (!fetched) return "never";
    uint64_t s = now > fetched ? now - fetched : 0;
    char buf[24];
    if (s < 90) return "just now";
    if (s < 3600) { std::snprintf(buf, sizeof buf, "%llu min ago", (unsigned long long) (s / 60)); return buf; }
    if (s < 86400) { std::snprintf(buf, sizeof buf, "%llu h ago", (unsigned long long) (s / 3600)); return buf; }
    std::snprintf(buf, sizeof buf, "%llu d ago", (unsigned long long) (s / 86400));
    return buf;
}

// ---- service ------------------------------------------------------------------------------

std::string WeatherService::cache_path()
{
    return state_dir() + "/weather.cache";
}

WeatherService::WeatherService(JobQueue &jobs): jobs_(jobs) {}

void WeatherService::load_cache()
{
    std::ifstream f(cache_path());
    if (!f) return;
    std::ostringstream buf;
    buf << f.rdbuf();
    WeatherSnapshot s;
    if (snapshot_from_cache(buf.str(), s)) {
        snap_ = std::move(s);
        gen_++;
        Foyer::logger::info("weather: cache loaded ({} {})", snap_.place, snap_.units);
    }
}

void WeatherService::refresh(const WeatherRequest &req, std::function<void()> on_done)
{
    if (in_flight_ || !req.valid()) {
        if (on_done) on_done();
        return;
    }
    in_flight_ = true;
    auto finish = [this](bool dirty, std::function<void()> done) {
        if (dirty) {
            gen_++;
            save_cache();
        }
        in_flight_ = false;
        if (done) done();
    };
    jobs_.run(curl_cmd(forecast_url(req.latitude, req.longitude, req.units, req.forecast_days)),
              [this, req, finish, on_done](const JobResult &res) {
        bool dirty = false;
        if (res.ok && parse_forecast(res.output, snap_)) {
            snap_.place = req.place;
            snap_.latitude = req.latitude;
            snap_.longitude = req.longitude;
            snap_.units = req.units;
            dirty = true;
        } else {
            Foyer::logger::info("weather: forecast unavailable (fetched={} exit={})",
                                (int) res.ok, res.exit_code);
        }
        if (!req.alerts_allowed()) {
            if (!snap_.alerts.empty()) {
                snap_.alerts.clear();
                dirty = true;
            }
            finish(dirty, on_done);
            return;
        }
        // NWS active alerts (US, or unknown/manual coords: a 400 just means
        // "not covered" — keep whatever we had).
        jobs_.run(curl_cmd(alerts_url(req.latitude, req.longitude), kNwsUA),
                  [this, dirty, finish, on_done](const JobResult &r2) {
            std::vector<WeatherAlert> alerts;
            bool d = dirty;   // captures are const; work on a copy
            if (r2.ok && parse_nws_alerts(r2.output, alerts)) {
                snap_.alerts = std::move(alerts);
                d = true;
            } else {
                Foyer::logger::info("weather: alerts unavailable (fetched={} exit={})",
                                    (int) r2.ok, r2.exit_code);
            }
            finish(d, on_done);
        }, JobQueue::Lane::Network);
    }, JobQueue::Lane::Network);
}

void WeatherService::geocode(const std::string &query,
                             std::function<void(bool ok, std::vector<GeoPlace> places)> done)
{
    if (query.empty()) {
        if (done) done(false, {});
        return;
    }
    jobs_.run(curl_cmd(geocode_url(query)), [done](const JobResult &res) {
        std::vector<GeoPlace> places;
        bool ok = res.ok && parse_geocode(res.output, places);
        if (!ok) Foyer::logger::info("weather: geocode failed (fetched={} exit={})", (int) res.ok, res.exit_code);
        if (done) done(ok, std::move(places));
    }, JobQueue::Lane::Network);
}

void WeatherService::save_cache()
{
    write_file_atomic(cache_path(), snapshot_to_cache(snap_));
}

}  // namespace Foyer
