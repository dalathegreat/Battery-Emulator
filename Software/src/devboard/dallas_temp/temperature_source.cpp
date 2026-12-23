#include "temperature_source.h"

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include <math.h>
#include <string>
#include "../utils/logging.h"
#include "dallas_temp.h"

namespace {
class TemperatureSource {
 public:
  void pick(const char* sensor_id) {
    id_ = sensor_id;
    sensor_ = nullptr;
    looked_up_ = false;
  }

  bool read(int16_t& temperature_dC) {
    if (!looked_up_) {  // at the first use, as the settings are loaded before the sensors are set up
      looked_up_ = true;
      look_up();
    }
    float celsius;
    if (sensor_ == nullptr || !sensor_->temperature(celsius)) {
      return false;
    }
    temperature_dC = lroundf(celsius * 10);
    return true;
  }

 private:
  void look_up() {
    if (id_.empty()) {
      return;
    }
    sensor_ = find_dallas_temp(id_.c_str());
    if (sensor_ == nullptr) {
      LOG_SET_NEXT_SEVERITY(4);  // warning
      logging.printf("Temperature sensor %s is not configured, so the battery's temperature is used instead\n",
                     id_.c_str());
    }
  }

  std::string id_;
  const DallasTemp* sensor_ = nullptr;
  bool looked_up_ = false;
};

TemperatureSource inverter_source;
TemperatureSource qnhck_source;
}  // namespace

void set_temperature_sources(const char* inverter_sensor_id, const char* qnhck_sensor_id) {
  inverter_source.pick(inverter_sensor_id);
  qnhck_source.pick(qnhck_sensor_id);
}

bool inverter_sensor_temperature_dC(int16_t& temperature_dC) {
  return inverter_source.read(temperature_dC);
}

bool qnhck_sensor_temperature_dC(int16_t& temperature_dC) {
  return qnhck_source.read(temperature_dC);
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST
