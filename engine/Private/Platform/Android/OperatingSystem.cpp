// Android half of DiagnosticBundle::OperatingSystem (ADR-0251, ANDROID_PORTABILITY.md
// "Diagnostics"): the Android release, API level and device model. Never the serial number,
// build fingerprint or any other identifier.

#include "engine/Public/Diagnostics/DiagnosticBundle.h"

#include <format>

#include <android/api-level.h>
#include <sys/system_properties.h>

namespace unsignedhx {

namespace {
    /** A system property, "" when unset. */
    std::string Property(const char* Name) {
        char Value[PROP_VALUE_MAX] = {};
        const int Length = __system_property_get(Name, Value);
        return Length > 0 ? std::string(Value, static_cast<std::size_t>(Length)) : std::string();
    }
} // namespace

std::string DiagnosticBundle::OperatingSystem() {
    const std::string Release = Property("ro.build.version.release");
    const std::string Manufacturer = Property("ro.product.manufacturer");
    const std::string Model = Property("ro.product.model");
    return std::format("Android {} (API {}), {} {}", Release.empty() ? "?" : Release, android_get_device_api_level(),
                       Manufacturer.empty() ? "unknown" : Manufacturer, Model.empty() ? "device" : Model);
}

} // namespace unsignedhx
