#pragma once

#include <Adafruit_Sensor.h>
#include <DHT.h>
#include <DHT_U.h>
#include <VL53L1X.h>
#include <Log.h>

class MovingAverage {
    private:
        int* values;
        int size;
        int index = 0;
        int sum = 0;
        int count = 0;

    public:
        MovingAverage(int size):
                size(size) {
            values = new int[size];
            for (int i = 0; i < size; i++) {
                values[i] = 0;
            }
        }

        ~MovingAverage() {
            delete[] values;
        }

        int add(int value) {
            if (count < size) {
                count++;
            }
            sum -= values[index];
            values[index] = value;
            sum += value;
            index = (index + 1) % size;
            return sum / size;
        }

        int get() {
            return sum / size;
        }

        bool isFull() {
            return count == size;
        }
};

template <typename VALUE_TYPE>
class SensorBase {
    private:
        uint8_t pin;
        unsigned long pullMillis;
        unsigned long lastPullMillis = 0;

        VALUE_TYPE value;
        std::vector<std::function<void(VALUE_TYPE)>> onChangeListeners;

    protected:
        bool shouldPull() {
            unsigned long currentMillis = millis();
            if (currentMillis - lastPullMillis > pullMillis) {
                lastPullMillis = currentMillis;
                return true;
            } else {
                return false;
            }
        }
        
        unsigned long getLastPullMillis() {
            return lastPullMillis;
        }

        /*
         * Read the sensor and set the value.
     * Always triggers listeners - change detection should be handled by pipeline processors.
     * Returns true for compatibility.
    */
    virtual bool doRead() = 0;

    bool setValue(VALUE_TYPE value) {
        this->value = value;
        for (auto& listener : onChangeListeners) {
            listener(value);
        }
        return true;
    }

public:
        SensorBase(uint8_t pin, unsigned long pullMillis): 
                pin(pin),
                pullMillis(pullMillis) {
        }

        bool read() {
            if (!shouldPull()) {
                return false;
            }
            return doRead();
        }

        uint8_t getPin() {
            return pin;
        }

        VALUE_TYPE getValue() {
            return value;
        }

        void addOnChangeListener(std::function<void(VALUE_TYPE)> onChangeListener) {
            this->onChangeListeners.push_back(onChangeListener);
        }
};

class DigitalReadSensor : public SensorBase<bool> {

    public:
        DigitalReadSensor(uint8_t pin, unsigned long pullMillis, uint8_t pinInputMode = INPUT):
                SensorBase(pin, pullMillis) {
            pinMode(pin, pinInputMode);
        }

        bool doRead() {
            // Log::infoln("Reading digital pin %d: %d", getPin(), digitalRead(getPin()));
            return setValue(digitalRead(getPin()) == HIGH);
        }
};

class AnalogReadSensor : public SensorBase<uint16_t> {

    public:
        AnalogReadSensor(uint8_t pin, unsigned long pullMillis):
                SensorBase(pin, pullMillis) {
            pinMode(pin, INPUT);
            analogReadResolution(13);
        }

        bool doRead() {
            return setValue(analogRead(getPin()));
        }
};

class TouchSensor : public SensorBase<bool> {
    private:
        int threshold;

        uint8_t veryfingTouch = 0;
        bool unveryfiedTouch = false;
        MovingAverage* nonTouchedAverage = new MovingAverage(10);

        /**
         * Return true if touch is detected, false otherwise.
         */
        bool doRead() {
            int currentRead = touchRead(getPin());
            if (nonTouchedAverage->isFull() && abs(nonTouchedAverage->get() - currentRead) > threshold) {
                // Log::infoln("Touched. Avg touch %d, current touch %d", nonTouchedAverage->get(), currentRead);
                return true;
            } else {
                nonTouchedAverage->add(currentRead);
                // Log::infoln("NO touch. Avg touch %d, current touch %d", nonTouchedAverage->get(), currentRead);
                return false;
            }
        }

    public:
        TouchSensor(uint8_t pin, unsigned long pullMillis, int threshold):
                SensorBase(pin, pullMillis),
                threshold(threshold) {
            pinMode(pin, INPUT);
        }

        // threat as touched when 3 consecutive reads are detected
        bool read() {
            if (shouldPull()) {
                veryfingTouch = 1;
                unveryfiedTouch = doRead();
                if (unveryfiedTouch) {
                    return false;
                } else {
                    return setValue(false);
                }
            } else if (unveryfiedTouch && (millis() - getLastPullMillis() > 10 * veryfingTouch)) {
                // if short time passed since last touched, verify the touch
                // Log.infoln("Verifying touch. unveryfiedTouch: %d, veryfingTouch: %d", unveryfiedTouch ? 1 : 0, veryfingTouch);
                if (doRead()) {
                    veryfingTouch++;
                    if (veryfingTouch == 3) {
                        unveryfiedTouch = false; // prevent verification untill next pull time
                        return setValue(true);
                    } else {
                        return false;
                    }
                } else {
                    unveryfiedTouch = false; // if no-touch prevent verification untill next pull time
                    return setValue(false);
                }
            } else {
                return false;
            }
        }
};

struct HumTemp {
    float humidity;
    float temperature;

    bool operator==(const HumTemp& other) const {
        return humidity == other.humidity && temperature == other.temperature;
    }

    bool operator!=(const HumTemp& other) const {
        return !(*this == other);
    }
};

class HumTempSensor : public SensorBase<HumTemp> {
    private:
        DHT_Unified* dht;

    public:
        HumTempSensor(uint8_t pin, unsigned long pullMillis):
                SensorBase(pin, pullMillis) {
            pinMode(pin, INPUT_PULLUP);
            dht = new DHT_Unified(pin, DHT22);
            dht->begin();
        }

        bool doRead() {
            sensors_event_t tempEvent;
            sensors_event_t humidityEvent;
            dht->temperature().getEvent(&tempEvent);
            dht->humidity().getEvent(&humidityEvent);
            return setValue({humidityEvent.relative_humidity, tempEvent.temperature});
        }
};

class DistanceSensor : public SensorBase<int> {
    private:
        VL53L1X sensor;
        uint8_t sdaPin;
        uint8_t sclPin;
        unsigned long pullMillis;
        bool initialized = false;
        uint8_t invalidReadStreak = 0;

        bool initSensor() {
            Wire.begin(sdaPin, sclPin);
            Wire.setClock(400000); // use 400 kHz I2C
            if (!sensor.init()) {
                Log::error("Failed to detect and initialize sensor!");
                initialized = false;
                return false;
            }

            sensor.setDistanceMode(VL53L1X::Long);
            sensor.setMeasurementTimingBudget(33000);
            sensor.startContinuous(pullMillis);
            initialized = true;
            invalidReadStreak = 0;
            Log::infoln("VL53L1X initialized.");
            return true;
        }

    public:
        DistanceSensor(uint8_t sdaPin, uint8_t sclPin, unsigned long pullMillis):
                SensorBase(sdaPin, pullMillis),
                sdaPin(sdaPin),
                sclPin(sclPin),
                pullMillis(pullMillis) {
            initSensor();
        }

        bool doRead() {
            if (!initialized) {
                initSensor();
            }

            uint16_t distance = sensor.read(false);
            auto status = sensor.ranging_data.range_status;

            if (status != VL53L1X::RangeValid &&
                status != VL53L1X::RangeValidMinRangeClipped &&
                status != VL53L1X::RangeValidNoWrapCheckFail) {
                Log::warningln("VL53L1X measurement status: %d", static_cast<int>(status));

                if (++invalidReadStreak >= 10) {
                    Log::warningln("VL53L1X reinitializing after repeated invalid reads");
                    initialized = false;
                    initSensor();
                }
                return false;
            }

            if (distance == 0) {
                return false;
            }

            invalidReadStreak = 0;
            return setValue(static_cast<int>(distance));
        }
};


