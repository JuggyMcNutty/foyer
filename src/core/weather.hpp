#pragma once
// Weather widget data: Open-Meteo forecast + geocoding, NWS active alerts
// (US only), and a last-known-good cache in the state dir.
//
// The pure parts (URL building, WMO code table, response parsing, cache
// serialization) are unit-tested in tests/test_weather.cpp. WeatherService
// does the async fetching through the JobQueue (curl); it never blocks the
// UI thread and never toasts on failure — the widget simply keeps showing
// the last cached snapshot.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Foyer {

class JobQueue;

// ---- data -------------------------------------------------------------------------

struct WeatherDay {
    std::string date;                 // YYYY-MM-DD, location-local
    int code = 0;                     // WMO weather code (day representative)
    double max = 0, min = 0;          // configured units
};

struct WeatherAlert {
    std::string event;                // "Coastal Flood Statement"
    std::string severity;             // NWS: Minor/Moderate/Severe/Extreme
    std::string expires;              // ISO8601
};

struct WeatherSnapshot {
    bool valid = false;
    std::string place;                // display name
    double latitude = 0, longitude = 0;
    std::string units = "celsius";    // "celsius" | "fahrenheit"
    // current
    double temp = 0, apparent = 0, wind = 0;
    int humidity = -1;
    int code = -1;                    // WMO code
    bool day = true;                  // day/night for the icon
    // daily (forecast_days, location-local)
    std::vector<WeatherDay> days;
    std::vector<WeatherAlert> alerts; // NWS, severity-sorted; display top 2
    uint64_t fetched = 0;             // epoch seconds
};

struct GeoPlace {
    std::string name, admin1, country, country_code, timezone;
    double latitude = 0, longitude = 0;
    int population = 0;
    std::string label() const;        // "Delft, South Holland, NL"
};

// What App hands the service (mirrors Settings::weather; keeps this header
// free of SDL/settings includes).
struct WeatherRequest {
    std::string place;
    double latitude = 0, longitude = 0;
    std::string country;              // "" = unknown (manual coords)
    std::string units = "celsius";
    int forecast_days = 3;
    bool alerts_allowed() const { return country.empty() || country == "US"; }
    bool valid() const { return latitude != 0 || longitude != 0; }
};

// ---- pure helpers (unit-tested) ----------------------------------------------------

std::string url_encode(const std::string &s);
std::string forecast_url(double lat, double lon, const std::string &units, int days);
std::string geocode_url(const std::string &query);
std::string alerts_url(double lat, double lon);

struct WmoInfo { const char *label; const char *icon; };
// day selects the day/night icon variant for clear/partly-clear codes.
WmoInfo wmo_info(int code, bool day = true);

// Fills current + daily; false when the payload is not a forecast response
// (out is left untouched).
bool parse_forecast(const std::string &json, WeatherSnapshot &out);
// Geocoding search results (name search UI). false on a non-results payload.
bool parse_geocode(const std::string &json, std::vector<GeoPlace> &out);
// NWS active alerts. false on a non-alerts payload (e.g. the 400 problem
// JSON for non-US points); out is cleared either way.
bool parse_nws_alerts(const std::string &json, std::vector<WeatherAlert> &out);

std::string snapshot_to_cache(const WeatherSnapshot &s);
bool snapshot_from_cache(const std::string &text, WeatherSnapshot &out);

// Human age of a snapshot: "just now", "5 min ago", "3 h ago", "2 d ago".
std::string weather_age(uint64_t fetched, uint64_t now);

// ---- service ------------------------------------------------------------------------

class WeatherService {
public:
    explicit WeatherService(JobQueue &jobs);

    const WeatherSnapshot& snapshot() const { return snap_; }
    // Bumped whenever the snapshot changes (Shell polls this in tick()).
    uint64_t generation() const { return gen_; }
    bool in_flight() const { return in_flight_; }

    // Async: forecast, then NWS alerts when allowed. on_done (main thread)
    // fires once per refresh after the snapshot may have changed — for
    // ui::invalidate(). Failures keep the previous snapshot, no toast.
    void refresh(const WeatherRequest &req, std::function<void()> on_done = {});

    // Async geocoding search for the settings page.
    void geocode(const std::string &query,
                 std::function<void(bool ok, std::vector<GeoPlace> places)> done);

    // Last-known-good cache in the state dir (loaded at startup so the
    // widget paints instantly; written after every successful refresh).
    static std::string cache_path();
    void load_cache();

private:
    JobQueue &jobs_;
    WeatherSnapshot snap_;
    uint64_t gen_ = 0;
    bool in_flight_ = false;
    void save_cache();
};

}  // namespace Foyer