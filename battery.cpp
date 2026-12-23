#include "battery.h"
#include <cmath>
#include <cstddef>

// Published run times: 24 min at 100 W for the Vesta 1000 (nix.ru), 18 min at 150 W for FSP's FP 1000 with
// the same two batteries. These three numbers give 24 and 15 min. The inverter with its transformer draws
// about 25 W by itself, which matters a lot at small loads.
const double BatteryModel::DefaultFactor = 0.55;
static const double InverterEfficiency = 0.80;
static const double InverterOwnWatts   = 25.0;

const double BatteryModel::DefaultSpread = 0.45;    // the first guess can be wrong by half
static const double SpreadPerDay = 0.02;            // what was learned slowly gets out of date

static const double Recovery      = 0.20;           // an empty battery gets about this much back just by resting
static const double FastestCharge = 2.0;            // the charger may be twice as fast as the setting says

static const double ChargeAtLowSignal  = 0.07;      // what is still left when the UPS says "battery low"
static const double ChargeAtLowVoltage = 0.035;     // here the battery counts as empty even if the UPS does not say it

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

static double Root(double a, double b, double c)
{
    return std::sqrt(a * a + b * b + c * c);
}

BatteryModel::BatteryModel()
    : ratedWatts(600), blockAh(7.0), blocks(2), chargeHours(6.6),
      factor(DefaultFactor), spread(DefaultSpread), lessons(0), lastLesson(0),
      lastRunMinutes(0), lastRunWatts(0), lastRunTime(0), charge(1.0), load(-1), most(1.0), voltCharge(1.0),
      lowSeconds(0), lessonAge(0), discharging(false), runFactor(DefaultFactor), usedUp(false)
{
    run = Run();
    run.startCharge = run.byVoltage = 1.0;
    run.factorBefore = DefaultFactor;
    run.spreadBefore = DefaultSpread;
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

void BatteryModel::ForgetLearned()
{
    factor = DefaultFactor;
    spread = DefaultSpread;
    lessons = 0;
    lastLesson = 0;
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

// ---------------------------------------------------------------------------------------------
// Learning

// A battery that was not full at the start: how full it was is an estimate too.
double BatteryModel::StartError() const
{
    return 0.4 * (1.0 - run.startCharge) / (run.startCharge > 0.05 ? run.startCharge : 0.05);
}

// What the present run says about the factor. Draws a line through the charge as the voltage shows it, and
// follows that line down to zero. Returns false when the run is too short to say anything.
bool BatteryModel::Judge(double &seen, double &error) const
{
    const double before = run.factorBefore;
    double u = 0, v = 0, var = 0, fall = 0;
    if (run.n >= 60) {
        u = run.u / run.n;
        v = run.v / run.n;
        var = run.uu / run.n - u * u;                   // how far the parts used are spread out
        fall = var > 1e-8 ? -(run.uv / run.n - u * v) / var : 0;    // charge lost per part used
    }
    // How much charge the line covers, taken cautiously: neither a flat nor a steep start proves much. Only when
    // the voltage falls fast is half of that fall believed at once, because then the battery may be worn out.
    double width = std::sqrt(12.0 * var), expected = width / before;
    double covered = width * fall;
    if (covered > expected)
        covered = covered / 2 > expected ? covered / 2 : expected;
    if (covered >= 0.10) {
        double end = u + v / fall;                      // the part used at which the line reaches zero
        if (end < run.used)
            end = run.used;                             // it is not empty yet
        seen = Clamp(end / run.startCharge, before / 4, before * 2);
        // Only the part that is still ahead is uncertain.
        double ahead = Clamp(1.0 - run.used / (seen * run.startCharge), 0.0, 1.0);
        error = Root(0.12, ahead * Root(0.35, 0.08 / covered, 0), StartError());
        return true;
    }
    // No line yet, but the voltage is higher than it could be if the battery were as small as assumed.
    double least = run.used / (0.15 + (run.startCharge > voltCharge ? run.startCharge - voltCharge : 0.0));
    if (run.seconds < 240 || least <= before)
        return false;
    seen = least < before * 2 ? least : before * 2;
    error = Root(0.40, StartError(), 0);
    return true;
}

// Puts together what was known and what was seen, each with the weight it deserves.
void BatteryModel::Combine(double &factor, double &spread, double seen, double error)
{
    double known = spread * spread, measured = error * error;
    double difference = std::log(seen / factor);
    // A good measurement that is far off means that the battery is a different one now, or has failed.
    if (error < 0.25 && known < difference * difference / 4)
        known = difference * difference / 4;
    double weight = known / (known + measured);
    factor = Clamp(factor * std::exp(weight * difference), 0.02, 3.0);
    // Similar outages repeat the same mistakes, so they never make the factor quite certain.
    double least = error * 0.6 < spread ? error * 0.6 : spread;
    spread = std::sqrt(known * (1.0 - weight));
    if (spread < least)
        spread = least;
}

// A run can be judged more than once. Each time it starts from what was known before the run.
void BatteryModel::Learn(double seen, double error, long long now)
{
    factor = run.factorBefore;
    spread = run.spreadBefore;
    Combine(factor, spread, seen, error);
    if (!run.counted)
        lessons++;
    run.counted = true;
    lastLesson = now;
    lessonAge = 0;
}

bool BatteryModel::EndRun(long long now)
{
    double seen, error;
    if (!discharging || usedUp || !Judge(seen, error))
        return false;
    Learn(seen, error, now);
    return true;
}

bool BatteryModel::UsedUp(double chargeLeft, double error, long long now)
{
    if (run.seconds < 5 || run.startCharge - chargeLeft < 0.05)
        return false;
    usedUp = true;
    double real = Clamp(run.used / (run.startCharge - chargeLeft), 0.02, 3.0);
    Learn(real, Root(error, StartError(), 0), now);
    runFactor = real;
    if (run.startCharge >= 0.8 && error < 0.2) {
        lastRunMinutes = run.seconds / 60.0;
        lastRunWatts = run.wattSeconds / run.seconds;
        lastRunTime = now;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------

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
    most = past == Unknown ? 1.0 : Clamp(savedCharge + Recovery + FastestCharge * hoursSince / chargeHours, charge, 1.0);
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
        bool news = discharging && EndRun(now);
        discharging = false;
        run.used = run.seconds = run.wattSeconds = 0;
        charge = Clamp(charge + seconds / 3600.0 / chargeHours, 0.0, 1.0);
        // While charging, the voltage climbs from about 12.6 V when empty to 13.5 V at three quarters. That
        // corrects the charge when nobody saw how long the battery has been charging. But right after a long outage
        // it climbs much faster than the battery fills, so there is a limit.
        most = Clamp(most + FastestCharge * seconds / 3600.0 / chargeHours, charge, 1.0);
        double atLeast = 0.75 * Clamp((volts / blocks - 12.6) / 0.9, 0.0, 1.0);
        if (atLeast > most)
            atLeast = most;
        if (charge < atLeast)
            charge = atLeast;
        return news;
    }

    if (!discharging) {
        // The first reading on battery starts a new run. The time before it was still on mains.
        discharging = true;
        double days = lastLesson > 0 && now > lastLesson ? (now - lastLesson) / 86400.0 : 0;
        run = Run();
        run.startCharge = charge;
        run.factorBefore = runFactor = factor;
        run.spreadBefore = Clamp(Root(spread, SpreadPerDay * std::sqrt(days), 0), 0.0, DefaultSpread);
        run.byVoltage = voltCharge = ChargeFromVoltage(volts, loadPercent);
        usedUp = false;
        lowSeconds = lessonAge = 0;
        return false;
    }

    double watts = Watts(loadPercent);
    run.used += seconds / 60.0 / DatasheetMinutes(watts);
    run.seconds += seconds;
    run.wattSeconds += watts * seconds;
    run.byVoltage = ChargeFromVoltage(volts, loadPercent);
    voltCharge += (run.byVoltage - voltCharge) * (1.0 - std::exp(-seconds / 20.0));
    lessonAge += seconds;

    // The voltage dips and recovers when the load arrives, so the first minute and a half is not used. At the
    // top of the scale the voltage says only "full", which gives no slope.
    if (run.seconds >= 90 && run.byVoltage < 0.98) {
        run.n += seconds;
        run.u += seconds * run.used;
        run.v += seconds * run.byVoltage;
        run.uu += seconds * run.used * run.used;
        run.uv += seconds * run.used * run.byVoltage;
    }
    double seen, error, target = run.factorBefore, unused = run.spreadBefore;
    if (Judge(seen, error))
        Combine(target, unused, seen, error);
    if (!usedUp)
        runFactor += (target - runFactor) * (1.0 - std::exp(-seconds / 30.0));

    // Charge counted from the time and the load, kept within reach of what the voltage says.
    double counted = run.startCharge - run.used / runFactor;
    if (run.seconds >= 60) {
        double highest = voltCharge + 0.12 + 0.15 * voltCharge;
        double lowest = voltCharge * 0.60 - 0.03;
        counted = Clamp(counted, lowest, highest);
    }
    double step = seconds / 60.0 * 0.40;                // move by at most 40 % per minute
    charge = Clamp(counted, charge - step, charge + step);

    // The signal can flicker while the load arrives or jumps, so it counts after half a minute and only when it
    // stays. While it stays, the battery keeps showing that it lasts longer.
    lowSeconds = batteryLow ? lowSeconds + seconds : 0;
    bool low = lowSeconds >= 5 && run.seconds >= 30, empty = run.seconds >= 60 && voltCharge < ChargeAtLowVoltage;
    bool news = (low || empty) && (!usedUp || lessonAge >= 30)
        && UsedUp(low ? ChargeAtLowSignal : ChargeAtLowVoltage, 0.12, now);
    if (batteryLow && charge > ChargeAtLowSignal)
        charge = ChargeAtLowSignal;
    if (empty && charge > ChargeAtLowVoltage)
        charge = ChargeAtLowVoltage;
    charge = Clamp(charge, 0.0, 1.0);
    most = Clamp(charge + Recovery, 0.0, 1.0);
    return news;
}
