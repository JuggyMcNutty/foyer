// Weather feature tests: minimal JSON reader, WMO code mapping, Open-Meteo
// forecast/geocoding parsing, NWS alert parsing, cache round-trip, settings.
#include "doctest.h"

#include <fstream>
#include <unistd.h>

#include "../src/external/json.hpp"
#include "../src/core/weather.hpp"
#include "../src/core/model.hpp"

using namespace Foyer;

// --- JSON reader ----------------------------------------------------------------

TEST_SUITE("JSON") {

TEST_CASE("scalars and containers") {
    auto r = json::parse(R"({"a":1,"b":-2.5,"c":true,"d":null,"e":"hi","f":[1,2,3]})");
    REQUIRE(r.ok);
    CHECK(r.root->is_object());
    CHECK(r.root->find("a")->as_int() == 1);
    CHECK(r.root->find("b")->as_number() == doctest::Approx(-2.5));
    CHECK(r.root->find("c")->as_bool() == true);
    CHECK(r.root->find("d")->is_null());
    CHECK(r.root->find("e")->as_string() == "hi");
    CHECK(r.root->find("f")->size() == 3);
    CHECK(r.root->find("f")->at(2)->as_int() == 3);
    CHECK(r.root->find("f")->at(3) == nullptr);
    CHECK(r.root->find("nope") == nullptr);
    CHECK(r.root->find("a")->find("x") == nullptr);   // not an object
}

TEST_CASE("nested lookup (Open-Meteo shape)") {
    auto r = json::parse(R"({"current":{"temperature_2m":7.2,"weather_code":3},
                            "daily":{"time":["2026-12-06"],"temperature_2m_max":[12.1]}})");
    REQUIRE(r.ok);
    const json::Value *cur = r.root->find("current");
    REQUIRE(cur);
    CHECK(cur->find("temperature_2m")->as_number() == doctest::Approx(7.2));
    const json::Value *daily = r.root->find("daily");
    REQUIRE(daily);
    CHECK(daily->find("time")->at(0)->as_string() == "2026-12-06");
    CHECK(daily->find("temperature_2m_max")->at(0)->as_number() == doctest::Approx(12.1));
}

TEST_CASE("escapes and utf-8") {
    auto r = json::parse(R"({"s":"a\"b\\c\/d\ne\t\u0041\u00e9\ud83d\udd00"})");
    REQUIRE(r.ok);
    std::string s = r.root->find("s")->as_string();
    CHECK(s == "a\"b\\c/d\ne\tA\u00e9\xf0\x9f\x94\x80");
}

TEST_CASE("defaults on wrong types") {
    auto r = json::parse(R"({"n":"42","b":7,"s":[1]})");
    REQUIRE(r.ok);
    CHECK(r.root->find("n")->as_number_or_string() == doctest::Approx(42));
    CHECK(r.root->find("n")->as_number(9) == 9);          // string is not a number
    CHECK(r.root->find("b")->as_int(3) == 7);             // number -> int (rounded)
    CHECK(r.root->find("b")->as_number() == 7);
    CHECK(r.root->find("s")->as_string("def") == "def");
    CHECK(r.root->find("missing") == nullptr);   // find() on a missing key
}

TEST_CASE("malformed input fails") {
    CHECK_FALSE(json::parse("").ok);
    CHECK_FALSE(json::parse("{").ok);
    CHECK_FALSE(json::parse("{\"a\":}").ok);
    CHECK_FALSE(json::parse("[1,]").ok);
    CHECK_FALSE(json::parse("{\"a\" 1}").ok);
    CHECK_FALSE(json::parse("nul").ok);
    CHECK_FALSE(json::parse("tru").ok);
    CHECK_FALSE(json::parse("\"unterminated").ok);
    CHECK_FALSE(json::parse("{} extra").ok);
    CHECK_FALSE(json::parse("{\"a\":01x}").ok);
    std::string deep(200, '[');
    deep += std::string(200, ']');
    CHECK_FALSE(json::parse(deep).ok);                     // depth limit
}

TEST_CASE("numbers") {
    auto r = json::parse(R"([0,-0,1e3,2.5E-2,12345678901234])");
    REQUIRE(r.ok);
    CHECK(r.root->at(0)->as_number() == 0);
    CHECK(r.root->at(2)->as_number() == doctest::Approx(1000));
    CHECK(r.root->at(3)->as_number() == doctest::Approx(0.025));
    CHECK(r.root->at(4)->as_number() == doctest::Approx(12345678901234));
}

}  // namespace JSON
// --- WMO codes ---------------------------------------------------------------------------

TEST_SUITE("Weather WMO") {

TEST_CASE("labels and icons") {
    CHECK(std::string(wmo_info(0, true).label) == "Sunny");
    CHECK(std::string(wmo_info(0).icon) == "weather-sun");
    CHECK(std::string(wmo_info(0, false).icon) == "weather-moon");
    CHECK(std::string(wmo_info(2).icon) == "weather-partly-day");
    CHECK(std::string(wmo_info(2, false).icon) == "weather-partly-night");
    CHECK(std::string(wmo_info(3).icon) == "weather-cloud");
    CHECK(std::string(wmo_info(63).icon) == "weather-rain");
    CHECK(std::string(wmo_info(75).icon) == "weather-snow");
    CHECK(std::string(wmo_info(95).icon) == "weather-thunder");
    CHECK(std::string(wmo_info(48).icon) == "weather-fog");
    CHECK(std::string(wmo_info(1234).icon) == "weather-cloud");   // unknown
    CHECK(!std::string(wmo_info(65).label).empty());
}

}  // namespace Weather WMO

// --- URLs ---------------------------------------------------------------------------------

TEST_SUITE("Weather URLs") {

TEST_CASE("forecast url carries units and coords") {
    std::string u = forecast_url(52.0114, 4.3556, "celsius", 3);
    CHECK(u.find("https://api.open-meteo.com/v1/forecast?") == 0);
    CHECK(u.find("latitude=52.0114") != std::string::npos);
    CHECK(u.find("longitude=4.3556") != std::string::npos);
    CHECK(u.find("temperature_2m") != std::string::npos);
    CHECK(u.find("temperature_unit=celsius") != std::string::npos);
    CHECK(u.find("wind_speed_unit=kmh") != std::string::npos);
    CHECK(u.find("forecast_days=3") != std::string::npos);
    std::string f = forecast_url(-74.006, 40.7128, "fahrenheit", 99);
    CHECK(f.find("temperature_unit=fahrenheit") != std::string::npos);
    CHECK(f.find("wind_speed_unit=mph") != std::string::npos);
    CHECK(f.find("forecast_days=7") != std::string::npos);   // clamped
}

TEST_CASE("geocode url encodes the query") {
    std::string u = geocode_url("New York");
    CHECK(u.find("name=New%20York") != std::string::npos);
    CHECK(geocode_url("a+b/c").find("a%2Bb%2Fc") != std::string::npos);
}

TEST_CASE("alerts url is a point query") {
    CHECK(alerts_url(40.7128, -74.0060) == "https://api.weather.gov/alerts/active?point=40.7128,-74.0060");
}

TEST_CASE("url_encode keeps unreserved chars") {
    CHECK(url_encode("aZ09-_.~") == "aZ09-_.~");
    CHECK(url_encode(" ") == "%20");
}

}  // namespace Weather URLs

// --- forecast parsing ------------------------------------------------------------------------

// Trimmed live response (api.open-meteo.com, Delft, 2026-12-06).
static const char *kForecast = R"({
  "latitude": 52.006, "longitude": 4.35, "timezone": "Europe/Amsterdam",
  "current_units": {"time": "iso8601", "temperature_2m": "\u00b0C", "weather_code": "wmo code"},
  "current": {"time": "2026-12-06T22:15", "interval": 900, "temperature_2m": 7.2,
              "apparent_temperature": 5.3, "weather_code": 3,
              "relative_humidity_2m": 90, "wind_speed_10m": 5.4, "is_day": 0},
  "daily_units": {"time": "iso8601", "weather_code": "wmo code", "temperature_2m_max": "\u00b0C"},
  "daily": {"time": ["2026-12-06", "2026-12-07", "2026-12-08"],
            "weather_code": [3, 61, 0],
            "temperature_2m_max": [12.1, 9.4, 8.8],
            "temperature_2m_min": [6.9, 4.2, 1.1]}
})";

TEST_SUITE("Weather parse") {

TEST_CASE("forecast: current + daily") {
    WeatherSnapshot s;
    REQUIRE(parse_forecast(kForecast, s));
    CHECK(s.valid);
    CHECK(s.temp == doctest::Approx(7.2));
    CHECK(s.apparent == doctest::Approx(5.3));
    CHECK(s.code == 3);
    CHECK(s.humidity == 90);
    CHECK(s.wind == doctest::Approx(5.4));
    CHECK(!s.day);
    REQUIRE(s.days.size() == 3);
    CHECK(s.days[0].date == "2026-12-06");
    CHECK(s.days[1].code == 61);
    CHECK(s.days[1].max == doctest::Approx(9.4));
    CHECK(s.days[2].min == doctest::Approx(1.1));
    CHECK(s.fetched > 0);
}

TEST_CASE("forecast: wrong payloads are rejected, out untouched") {
    WeatherSnapshot s;
    s.temp = 42;
    CHECK_FALSE(parse_forecast("{\"error\":true}", s));          // API error shape
    CHECK_FALSE(parse_forecast("not json", s));
    CHECK_FALSE(parse_forecast("{\"current\":{}}", s));          // no temperature_2m
    CHECK(s.temp == 42);
}

TEST_CASE("geocode: results and no-match") {
    std::vector<GeoPlace> places;
    REQUIRE(parse_geocode(R"({"results":[
        {"id":2757345,"name":"Delft","latitude":52.00667,"longitude":4.35556,
         "country_code":"NL","admin1":"South Holland","country":"The Netherlands",
         "timezone":"Europe/Amsterdam","population":95060}]})", places));
    REQUIRE(places.size() == 1);
    CHECK(places[0].name == "Delft");
    CHECK(places[0].latitude == doctest::Approx(52.00667));
    CHECK(places[0].label() == "Delft, South Holland, NL");
    // no matches: valid response without a results key
    CHECK(parse_geocode("{\"generationtime_ms\":0.5}", places));
    CHECK(places.empty());
    CHECK_FALSE(parse_geocode("nope", places));
}

TEST_CASE("nws alerts: parse, sort, reject problem JSON") {
    std::vector<WeatherAlert> alerts;
    REQUIRE(parse_nws_alerts(R"({"features":[
        {"properties":{"event":"Coastal Flood Statement","severity":"Minor",
                       "expires":"2026-12-07T09:00:00-05:00"}},
        {"properties":{"event":"Tornado Warning","severity":"Severe",
                       "expires":"2026-12-06T20:00:00-05:00"}},
        {"properties":{"event":"High Wind Watch","severity":"Moderate",
                       "ends":"2026-12-08T00:00:00-05:00"}}]})", alerts));
    REQUIRE(alerts.size() == 3);
    CHECK(alerts[0].event == "Tornado Warning");        // Severe first
    CHECK(alerts[1].event == "High Wind Watch");        // then Moderate
    CHECK(alerts[1].expires == "2026-12-08T00:00:00-05:00");   // "ends" fallback
    CHECK(alerts[2].event == "Coastal Flood Statement");
    // the non-US 400 problem body: rejected, list cleared
    CHECK_FALSE(parse_nws_alerts(R"({"error":true,"reason":"Invalid value","status":400})", alerts));
    CHECK(alerts.empty());
    // zero active alerts is valid
    CHECK(parse_nws_alerts("{\"features\":[]}", alerts));
    CHECK(alerts.empty());
}

}  // namespace Weather parse

// --- cache ------------------------------------------------------------------------------------

TEST_SUITE("Weather cache") {

TEST_CASE("snapshot round-trip") {
    WeatherSnapshot s;
    REQUIRE(parse_forecast(kForecast, s));
    s.place = "Delft, South Holland, NL";
    s.units = "celsius";
    s.latitude = 52.00667;
    s.longitude = 4.35556;
    s.alerts = {{"Tornado Warning", "Severe", "2026-12-06T20:00:00-05:00"}};
    WeatherSnapshot b;
    REQUIRE(snapshot_from_cache(snapshot_to_cache(s), b));
    CHECK(b.valid);
    CHECK(b.place == s.place);
    CHECK(b.temp == doctest::Approx(s.temp));
    CHECK(b.code == s.code);
    CHECK(!b.day);
    CHECK(b.humidity == 90);
    REQUIRE(b.days.size() == 3);
    CHECK(b.days[1].date == "2026-12-07");
    CHECK(b.days[1].max == doctest::Approx(9.4));
    REQUIRE(b.alerts.size() == 1);
    CHECK(b.alerts[0].event == "Tornado Warning");
    CHECK(b.alerts[0].severity == "Severe");
    CHECK(b.fetched == s.fetched);
}

TEST_CASE("age strings") {
    CHECK(weather_age(0, 100) == "never");
    CHECK(weather_age(1000, 1030) == "just now");
    CHECK(weather_age(1000, 1000 + 300) == "5 min ago");
    CHECK(weather_age(1000, 1000 + 3 * 3600) == "3 h ago");
    CHECK(weather_age(1000, 1000 + 2 * 86400) == "2 d ago");
    CHECK(weather_age(2000, 1000) == "just now");   // clock skew: clamped
}

TEST_CASE("garbage cache is rejected") {
    WeatherSnapshot b;
    CHECK_FALSE(snapshot_from_cache("", b));
    CHECK_FALSE(snapshot_from_cache("random text\nplace=x\n", b));
    CHECK_FALSE(snapshot_from_cache("foyer-weather-cache v1\nplace=x\n", b));   // no fetched=
}

}  // namespace Weather cache

// --- settings round-trip ----------------------------------------------------------------------

TEST_SUITE("Weather settings") {

TEST_CASE("[weather] section survives save/load") {
    std::string path = "/tmp/bl_test_weather_settings.toml";
    ::unlink(path.c_str());
    Settings s;
    s.weather.enabled = false;
    s.weather.place = "New York, NY, US";
    s.weather.latitude = 40.7128;
    s.weather.longitude = -74.006;
    s.weather.country = "US";
    s.weather.units = "fahrenheit";
    s.weather.forecast_days = 5;
    REQUIRE(save_settings(path, s));
    Settings b = load_settings(path);
    CHECK(!b.weather.enabled);
    CHECK(b.weather.place == s.weather.place);
    CHECK(b.weather.latitude == doctest::Approx(40.7128));
    CHECK(b.weather.longitude == doctest::Approx(-74.006));
    CHECK(b.weather.country == "US");
    CHECK(b.weather.units == "fahrenheit");
    CHECK(b.weather.forecast_days == 5);
    // defaults when the section is missing
    ::unlink(path.c_str());
    CHECK(save_settings(path, Settings{}));
    Settings d = load_settings(path);
    CHECK(d.weather.enabled);
    CHECK(d.weather.units == "celsius");
    CHECK(d.weather.latitude == 0);
    CHECK(d.weather.forecast_days == 3);
    // junk units fall back to celsius; days clamp
    {
        std::ofstream f(path);
        f << "[weather]\nunits = \"kelvin\"\nforecast_days = 99\n";
    }
    Settings j = load_settings(path);
    CHECK(j.weather.units == "celsius");
    CHECK(j.weather.forecast_days == 7);
    ::unlink(path.c_str());
}

}  // namespace Weather settings
