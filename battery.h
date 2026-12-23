// battery.h - estimates how full the battery is and how long it will last.
//
// The UPS itself only reports battery voltage and load, so the time is worked out here:
//   1. the load gives the power drawn from the battery,
//   2. the datasheet curve of a 12 V 7.2 Ah battery gives the run time at that power,
//   3. a correction factor brings it down to what this battery really does.
// The factor starts at a cautious value. During a power cut it is corrected by how fast the battery
// voltage falls, and it is replaced by a measured one when the battery has been used up: the UPS said
// "battery low", a full test came to its end, or the PC lost its power.
#pragma once

class BatteryModel
{
public:
    BatteryModel();

    // Fixed facts about the UPS (see Settings in the app).
    double ratedWatts;      // 600 W for the Vesta 1000
    double blockAh;         // capacity of one 12 V battery, 7 Ah
    int    blocks;          // number of 12 V batteries in series, 2 (the UPS reports 24 V)
    double chargeHours;     // time from empty to full

    // What was learned from real discharges.
    double factor;          // real run time / datasheet run time
    bool   learned;         // factor was measured, not guessed
    double lastRunMinutes;  // the last full run: how long ...
    double lastRunWatts;    // ... and at what average load
    long long lastRunTime;  // when it ended (time_t), 0 = never

    bool   measuring;       // the user runs the battery down on purpose to measure it

    // Charge, 0 to 1.
    double charge;

    // The present run on battery. It is saved all the time, because the PC may lose power any moment.
    struct Run
    {
        double startCharge;
        double used;            // part of the datasheet run time used so far
        double seconds, wattSeconds;
        double byVoltage;       // charge according to the voltage of the last reading
    } run;

    // What is known about the time before the first reading
    enum Past { Unknown, WasOnMains, WasOnBattery, LostPower };
    void Start(Past past, double savedCharge, double hoursSince, bool onBattery, double volts, double loadPercent);

    // One reading. Returns true when the factor was measured in this call.
    bool Update(double seconds, bool onBattery, double loadPercent, double volts, bool batteryLow,
                long long now);

    // The battery is used up: measures the factor from the run. Returns false when the run says nothing.
    bool FinishRun(double chargeLeft, long long now);
    bool LooksEmpty() const { return voltCharge < 0.30; }   // going by the voltage

    double MinutesLeft() const;                             // at the present (smoothed) load
    double MinutesToFull() const;
    double FullMinutes(double watts) const;                 // full battery, corrected
    double DatasheetMinutes(double watts) const;            // full battery, as in the datasheet
    double Watts(double loadPercent) const { return ratedWatts * loadPercent / 100.0; }

    void ForgetMeasured();                                  // after fitting new batteries

    static const double DefaultFactor;

private:
    double ChargeFromVoltage(double volts, double loadPercent) const;
    double FactorFromVoltage() const;

    double load;            // smoothed load, %
    double voltCharge;      // smoothed charge as seen from the voltage

    bool   discharging;
    double runFactor;       // factor, corrected for this run
    bool   runFinished;
    bool   refTaken;        // the point from which the fall of the voltage is measured
    double refUsed, refVoltCharge;
};
