#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimerEvent>

#include <ctime>

// The longest turn of the event loop while this existed. Counts the processor time of this
// thread where the system can tell it, so that other programs make no difference.
class TurnMeter : public QObject {
public:
    TurnMeter()
    {
        startTimer(0, Qt::PreciseTimer);
        last_ = now();
    }
    double worstMs()
    {
        look();
        return worst_;
    }

protected:
    void timerEvent(QTimerEvent *) override { look(); }

private:
    void look()
    {
        const double t = now();
        worst_ = qMax(worst_, t - last_);
        last_ = t;
    }
    static double now()
    {
#ifdef Q_OS_LINUX
        timespec t;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
#else
        static QElapsedTimer clock = [] { QElapsedTimer c; c.start(); return c; }();
        return double(clock.nsecsElapsed()) / 1e6;
#endif
    }
    double last_ = 0, worst_ = 0;
};
