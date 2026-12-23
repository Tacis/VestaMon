// battery.h - estimates how full the battery is and how long it will last.
//
// The UPS itself only reports battery voltage and load, so the time is worked out here:
//   1. the load gives the power drawn from the battery,
//   2. the datasheet curve of a 12 V 7.2 Ah battery gives the run time at that power,
//   3. a correction factor brings it down to what this battery really does.
//
// Nobody has to measure the battery for that. The factor starts at a cautious value, and every outage of
// more than a few minutes corrects it: the app draws a line through the falling battery voltage and sees where
// it will end. The closer the battery came to its end, the more an outage counts. So the estimate also
// follows a battery that wears out, or new ones.
#pragma once

class BatteryModel
{
public:
    BatteryModel();

    // Fixed facts about the UPS.
    double ratedWatts;      // 600 W for the Vesta 1000
    double blockAh;         // the datasheet curve is scaled to this capacity, 7 Ah
    int    blocks;          // number of 12 V batteries in series, 2 (the UPS reports 24 V)
    double chargeHours;     // time from empty to full

    // What was learned from outages.
    double factor;          // real run time / datasheet run time
    double spread;          // how uncertain the factor is, 0.1 = about 10 %
    int    lessons;         // number of outages that it was learned from
    long long lastLesson;   // when the last one ended (time_t), 0 = never
    double lastRunMinutes;  // the last run until the battery was empty: how long ...
    double lastRunWatts;    // ... and at what average load
    long long lastRunTime;  // when it ended (time_t), 0 = never

    // Charge, 0 to 1.
    double charge;

    // The present run on battery. It is saved all the time, because the PC may lose power any moment.
    struct Run
    {
        double startCharge;
        double used;            // part of the datasheet run time used so far
        double seconds, wattSeconds;
        double byVoltage;       // charge according to the voltage of the last reading
        double factorBefore;    // what was known before this run
        double spreadBefore;
        bool   counted;         // it is one of the lessons already
        // Sums for the line through "charge by voltage" against "part used", weighted with the time
        double n, u, v, uu, uv;
    } run;

    // What is known about the time before the first reading
    enum Past { Unknown, WasOnMains, WasOnBattery, LostPower };
    void Start(Past past, double savedCharge, double hoursSince, bool onBattery, double volts, double loadPercent);

    // One reading. Returns true when it taught something that has to be saved.
    bool Update(double seconds, bool onBattery, double loadPercent, double volts, bool batteryLow,
                long long now);

    // The run is over before the battery was empty, or the app closes: learns from what was seen.
    // Returns false when it was too short.
    bool EndRun(long long now);

    // The battery is used up. error: how much this can be trusted, 0.1 = within about 10 %.
    bool UsedUp(double chargeLeft, double error, long long now);

    double MinutesLeft() const;                             // at the present (smoothed) load
    double MinutesToFull() const;
    double FullMinutes(double watts) const;                 // full battery, corrected
    double DatasheetMinutes(double watts) const;            // full battery, as in the datasheet
    double Watts(double loadPercent) const { return ratedWatts * loadPercent / 100.0; }
    double SmoothWatts() const { return load < 0 ? 0 : Watts(load); }

    void ForgetLearned();                                   // after fitting new batteries

    static const double DefaultFactor, DefaultSpread;

private:
    double ChargeFromVoltage(double volts, double loadPercent) const;
    bool   Judge(double &seen, double &error) const;
    void   Learn(double seen, double error, long long now);
    static void Combine(double &factor, double &spread, double seen, double error);
    double StartError() const;

    double load;            // smoothed load, %
    double most;            // the most that the battery can hold by now, 0 to 1
    double voltCharge;      // smoothed charge as seen from the voltage
    double lowSeconds;      // for how long the UPS has been saying "battery low"
    double lessonAge;       // seconds since the last lesson of this run

    bool   discharging;
    double runFactor;       // factor, corrected by this run so far
    bool   usedUp;          // the battery came to its end in this run
};
