/*
 * Copyright (C) 2026 BlissLabs
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>

#include <dirent.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr char kPowerSupplyPath[] = "/sys/class/power_supply";
constexpr char kBatteryCapacityProp[] = "ro.bliss.battery_capacity";

bool readTrimmed(const std::string& path, std::string* out) {
    if (!android::base::ReadFileToString(path, out)) {
        return false;
    }
    *out = android::base::Trim(*out);
    return !out->empty();
}

int64_t readPositiveInt64(const std::string& path) {
    std::string raw;
    if (!readTrimmed(path, &raw)) {
        return 0;
    }
    int64_t value = 0;
    if (!android::base::ParseInt(raw, &value) || value <= 0) {
        return 0;
    }
    return value;
}

bool isScopedPowerSupply(const std::string& dir_path) {
    std::string scope;
    return readTrimmed(dir_path + "/scope", &scope) && scope == "Device";
}

int64_t readBatteryCapacityMah(const std::string& dir_path) {
    std::string type;
    if (!readTrimmed(dir_path + "/type", &type) || type != "Battery") {
        return 0;
    }

    // Skip sub-component / peripheral batteries (e.g. stylus, wireless input devices).
    if (isScopedPowerSupply(dir_path)) {
        return 0;
    }

    // Skip physically absent battery bays when 'present' is explicitly reported as 0.
    std::string present;
    if (readTrimmed(dir_path + "/present", &present) && present == "0") {
        return 0;
    }

    // Prefer charge-based capacity (uAh): charge_full_design -> charge_full.
    int64_t charge_uah = readPositiveInt64(dir_path + "/charge_full_design");
    if (charge_uah == 0) {
        charge_uah = readPositiveInt64(dir_path + "/charge_full");
    }
    if (charge_uah > 0) {
        return std::llround(static_cast<double>(charge_uah) / 1000.0);
    }

    // Fall back to energy-based capacity (uWh): energy_full_design -> energy_full,
    // converted to mAh using voltage_min_design (falling back to voltage_now).
    int64_t energy_uwh = readPositiveInt64(dir_path + "/energy_full_design");
    if (energy_uwh == 0) {
        energy_uwh = readPositiveInt64(dir_path + "/energy_full");
    }
    if (energy_uwh > 0) {
        int64_t voltage_uv = readPositiveInt64(dir_path + "/voltage_min_design");
        if (voltage_uv == 0) {
            voltage_uv = readPositiveInt64(dir_path + "/voltage_now");
        }
        if (voltage_uv > 0) {
            // (uWh / uV) = Ah; multiply by 1000 to get mAh.
            return std::llround((static_cast<double>(energy_uwh) * 1000.0) /
                                static_cast<double>(voltage_uv));
        }
    }

    return 0;
}

}  // namespace

int main(int, char* argv[]) {
    android::base::InitLogging(argv, &android::base::KernelLogger);

    std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(kPowerSupplyPath), closedir);
    if (!dir) {
        PLOG(WARNING) << "Failed to open " << kPowerSupplyPath;
        return 0;
    }

    std::vector<std::string> entries;
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir.get())) != nullptr) {
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        entries.emplace_back(entry->d_name);
    }
    std::sort(entries.begin(), entries.end());

    for (const auto& name : entries) {
        std::string path = std::string(kPowerSupplyPath) + "/" + name;
        int64_t capacity_mah = readBatteryCapacityMah(path);
        if (capacity_mah > 0 && capacity_mah <= INT_MAX) {
            if (!android::base::SetProperty(kBatteryCapacityProp, std::to_string(capacity_mah))) {
                LOG(ERROR) << "Failed to set " << kBatteryCapacityProp << " to " << capacity_mah;
                return 1;
            }
            LOG(INFO) << "Set " << kBatteryCapacityProp << " to " << capacity_mah
                      << " mAh (from " << name << ")";
            return 0;
        }
    }

    LOG(INFO) << "No system battery capacity found, leaving " << kBatteryCapacityProp << " unset";
    return 0;
}
