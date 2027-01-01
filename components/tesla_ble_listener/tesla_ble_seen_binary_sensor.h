#pragma once

#include "esphome/core/defines.h"
#ifdef USE_BINARY_SENSOR

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/core/component.h"
#include "tesla_ble_listener.h"

namespace esphome
{
  namespace tesla_ble_listener
  {

    // On while the car is connected or has been seen in the last timeout_ ms. Unknown after a boot until the car is seen or timeout_ has passed.
    class TeslaBLESeenBinarySensor : public binary_sensor::BinarySensor, public Component
    {
    public:
      void set_listener(TeslaBLEListener *listener) { listener_ = listener; }
      void set_timeout(uint32_t timeout) { timeout_ = timeout; }

      void setup() override
      {
        last_seen_ = millis();
        listener_->add_on_seen_callback([this]() { this->seen(); });
        this->set_interval(1000, [this]() { this->check(); });
      }

      void seen()
      {
        last_seen_ = millis();
        waiting_ = true;
        this->publish_state(true);
      }

      void check()
      {
        if (listener_->is_connected())
        {
          this->seen();
        }
        else if (waiting_ && (millis() - last_seen_) >= timeout_)
        {
          waiting_ = false;
          this->publish_state(false);
        }
      }

    protected:
      TeslaBLEListener *listener_{nullptr};
      uint32_t timeout_{300000};
      uint32_t last_seen_{0};
      bool waiting_{true}; // Waiting for timeout_ to pass without seeing the car
    };

  } // namespace tesla_ble_listener
} // namespace esphome

#endif // USE_BINARY_SENSOR
