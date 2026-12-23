#include "battery.h"
#include <cmath>
#include <cstddef>

// Published run times: 24 min at 100 W for the Vesta 1000 (nix.ru), 18 min at 150 W for FSP's FP 1000 with
// the same two batteries. These three numbers give 24 and 15 min. The inverter with its transformer draws
// about 25 W by itself, which matters a lot at small loads.
const double BatteryModel::DefaultFactor = 0.55;
static const double InverterEfficiency = 0.80;
static const double InverterOwnWatts   = 25.0;

static const double ChargeAtLowSignal  = 0.07;      // what is still left when the UPS says "battery low"
static const double ChargeAtLowVoltage = 0.035;     // here a measurement ends when the UPS did not say it

// CSB GP1272 (12 V, 7.2 Ah), constant power to 10.02 V at 25 C: watts per battery, minutes.
static const double Curve[][2] = {
    { 552, 2 }, { 387, 4 }, { 352, 5 }, { 230, 10 }, { 172, 15 }, { 103, 30 }, { 60.2, 60 },
    { 44.0, 90 }, { 35.0, 120 }, { 25.3, 180 }, { 17.0, 300 }, { 11.4, 480 }, { 5.03, 1200 }
};
static const int CurvePoints = sizeof(Curve) / sizeof(Curve[0]);

// Voltage of a 12 V battery during discharge, with the drop caused by the load added back.
static const double VoltageCurve[][2] = {
    { 12.70, 1.00 }, { 12.45, 0.75 }, { 12.15, 0.50 }, { 11.80, 0.25 }, { 11.45, 0.10 }, { 10.50, 0.0 }
};
static const int VoltagePoints = sizeof(VoltageCurve) / sizeof(VoltageCurve[0]);

static double Clamp(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

BatteryModel::BatteryModel()
    : ratedWatts(600), blockAh(7.0), blocks(2), chargeHours(6.6),
      factor(DefaultFactor), learned(false), lastRunMinutes(0), lastRunWatts(0), lastRunTime(0),
      measuring(false), charge(1.0), load(-1), voltCharge(1.0), discharging(false), runFactor(DefaultFactor),
      runFinished(false), refTaken(false), refUsed(0), refVoltCharge(1.0)
{
    run.startCharge = 1.0;
    run.used = run.seconds = run.wattSeconds = 0;
    run.byVoltage = 1.0;
}

double BatteryModel::DatasheetMinutes(double watts) const
{
    double w = (watts / InverterEfficiency + InverterOwnWatts) / blocks * 7.2 / blockAh;

    // Straight line between the points on a log-log scale; the end slopes continue outside the table.
    int i = 0;
    while (i < CurvePoints - 2 && w < Curve[i + 1][0])
        i++;
    double x0 = std::log(Curve[i][0]), x1 = std::log(Curve[i + 1][0]);
    double y0 = std::log(Curve[i][1]), y1 = std::log(Curve[i + 1][1]);
    return std::exp(y0 + (std::log(w) - x0) * (y1 - y0) / (x1 - x0));
}

double BatteryModel::FullMinutes(double watts) const
{
    return DatasheetMinutes(watts) * factor;
}

double BatteryModel::MinutesLeft() const
{
    if (load < 0)
        return 0;
    return DatasheetMinutes(Watts(load)) * (discharging ? runFactor : factor) * charge;
}

double BatteryModel::MinutesToFull() const
{
    return (1.0 - charge) * chargeHours * 60.0;
}

void BatteryModel::ForgetMeasured()
{
    factor = DefaultFactor;
    learned = false;
    lastRunMinutes = lastRunWatts = 0;
    lastRunTime = 0;
}

double BatteryModel::ChargeFromVoltage(double volts, double loadPercent) const
{
    double watts = Watts(loadPercent) / InverterEfficiency + InverterOwnWatts;
    double amps = watts / volts;
    double v = volts / blocks + amps * 0.045 * 7.2 / blockAh;

    if (v >= VoltageCurve[0][0])
        return 1.0;
    for (int i = 0; i < VoltagePoints - 1; i++) {
        if (v >= VoltageCurve[i + 1][0]) {
            double t = (v - VoltageCurve[i + 1][0]) / (VoltageCurve[i][0] - VoltageCurve[i + 1][0]);
            return VoltageCurve[i + 1][1] + t * (VoltageCurve[i][1] - VoltageCurve[i + 1][1]);
        }
    }
    return 0.0;
}

// Compares how much charge the voltage says is gone with how much the datasheet says is gone.
double BatteryModel::FactorFromVoltage() const
{
    double used = run.used - refUsed;
    double gone = refVoltCharge - voltCharge;
    if (!refTaken || used < 0.02)
        return factor;

    double seen = Clamp(used / (gone > 0.05 ? gone : 0.05), factor * 0.25, factor * 1.8);
    // The longer the run, the more the voltage is trusted; a measured factor is trusted more than a guess.
    double depth = gone > used ? gone : used;
    double trust = Clamp((depth - 0.08) / 0.35, 0.0, 1.0) * (learned ? 0.35 : 0.90);
    return std::exp(std::log(factor) * (1.0 - trust) + std::log(seen) * trust);
}

void BatteryModel::Start(Past past, double savedCharge, double hoursSince, bool onBattery, double volts, double loadPercent)
{
    load = loadPercent;
    discharging = false;
    if (onBattery)
        charge = past == WasOnMains || (past == WasOnBattery && hoursSince < 0.1) ? savedCharge
                                                                                 : ChargeFromVoltage(volts, loadPercent);
    else if (past == Unknown)
        charge = volts / blocks >= 13.3 ? 1.0 : 0.8;    // on charge at 13.3 V or more: normally full
    else if (past == WasOnMains || (past == WasOnBattery && hoursSince < 0.1))
        charge = savedCharge + hoursSince / chargeHours;
    else
        charge = savedCharge < 0.05 ? savedCharge : 0.05;   // used up; nobody knows for how long it has been charging
    charge = Clamp(charge, 0.0, 1.0);
}

bool BatteryModel::Update(double seconds, bool onBattery, double loadPercent, double volts, bool batteryLow,
                          long long now)
{
    // The load of a PC jumps all the time; without this the minutes would jump with it.
    if (load < 0)
        load = loadPercent;
    else
        load += (loadPercent - load) * (1.0 - std::exp(-seconds / 30.0));

    if (!onBattery) {
        discharging = false;
        run.used = run.seconds = run.wattSeconds = 0;
        charge = Clamp(charge + seconds / 3600.0 / chargeHours, 0.0, 1.0);
        // While charging, the voltage climbs from about 12.6 V when empty to 13.5 V at three quarters. That
        // corrects the charge when nobody saw how long the battery has been charging.
        double atLeast = 0.75 * Clamp((volts / blocks - 12.6) / 0.9, 0.0, 1.0);
        if (charge < atLeast)
            charge = atLeast;
        return false;
    }

    if (!discharging) {
        // The first reading on battery starts a new run. The time before it was still on mains.
        discharging = true;
        runFactor = factor;
        run.startCharge = charge;
        run.used = run.seconds = run.wattSeconds = 0;
        runFinished = refTaken = false;
        run.byVoltage = voltCharge = ChargeFromVoltage(volts, loadPercent);
        return false;
    }

    double watts = Watts(loadPercent);
    run.used += seconds / 60.0 / DatasheetMinutes(watts);
    run.seconds += seconds;
    run.wattSeconds += watts * seconds;
    run.byVoltage = ChargeFromVoltage(volts, loadPercent);
    voltCharge += (run.byVoltage - voltCharge) * (1.0 - std::exp(-seconds / 20.0));

    // The voltage dips and recovers when the load arrives, so the first minute is not used.
    if (!refTaken && run.seconds >= 60) {
        refTaken = true;
        refUsed = run.used;
        refVoltCharge = voltCharge;
    }
    runFactor += (FactorFromVoltage() - runFactor) * (1.0 - std::exp(-seconds / 30.0));

    // Charge counted from the time and the load, kept within reach of what the voltage says.
    double counted = run.startCharge - run.used / runFactor;
    if (refTaken) {
        double highest = voltCharge + 0.12 + 0.15 * voltCharge;
        double lowest = voltCharge * 0.60 - 0.03;
        counted = Clamp(counted, lowest, highest);
    }
    double step = seconds / 60.0 * 0.40;                // move by at most 40 % per minute
    charge = Clamp(counted, charge - step, charge + step);

    // The signal can flicker while the load arrives, so it counts after half a minute.
    bool measuredNow = batteryLow && run.seconds >= 30 && FinishRun(ChargeAtLowSignal, now);
    if (batteryLow && charge > ChargeAtLowSignal)
        charge = ChargeAtLowSignal;
    if (measuring && !runFinished && refTaken && voltCharge < ChargeAtLowVoltage) {
        measuredNow = FinishRun(ChargeAtLowVoltage, now);
        if (charge > ChargeAtLowVoltage)
            charge = ChargeAtLowVoltage;
    }
    charge = Clamp(charge, 0.0, 1.0);
    return measuredNow;
}

bool BatteryModel::FinishRun(double chargeLeft, long long now)
{
    if (runFinished || run.seconds < 5)
        return false;
    runFinished = true;
    if (run.startCharge < 0.5)
        return false;               // started half empty: too vague to measure anything

    double real = Clamp(run.used / (run.startCharge - chargeLeft), 0.02, 2.0);
    // The fuller the battery was, the more this run counts against what was known before. A run that was
    // made to measure the battery replaces it.
    factor = learned && !measuring ? factor + (real - factor) * 0.6 * run.startCharge : real;
    runFactor = real;
    learned = true;
    lastRunMinutes = run.seconds / 60.0;
    lastRunWatts = run.wattSeconds / run.seconds;
    lastRunTime = now;
    return true;
}
