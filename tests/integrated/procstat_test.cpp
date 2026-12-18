/*
 * procstat_test.cpp — focused unit tests for the /proc/<pid>/stat
 * state parser added to WaylandHelper (issue #7): a process is dead
 * for 'Z' (zombie) and 'X' (dead), alive for normal live states, and
 * unknown/malformed data is treated as dead, never as alive.
 * Built and run by the integrated test host (Qt6Core only).
 */
#include "waylandhelper.h"

#include <QByteArray>
#include <QTextStream>

static int failures = 0;

static void check(const char *name, const QByteArray &stat, bool expectedDead)
{
    const bool dead = SDDM::processStatIndicatesDead(stat);
    QTextStream(stdout) << (dead == expectedDead ? "[PASS] " : "[FAIL] ")
                        << name << " (dead=" << (dead ? "yes" : "no") << ")\n";
    if (dead != expectedDead)
        ++failures;
}

int main()
{
    // Dead states.
    check("Z zombie", "1234 (sddm-helper-start-wayland) Z 1 1234 1234 0 -1 0", true);
    check("X dead", "1234 (sddm-helper-start-wayland) X 1 1234 1234 0 -1 0", true);

    // Normal live states.
    check("R running", "1234 (weston) R 1 1234 1234 0 -1 0", false);
    check("S sleeping", "1234 (weston) S 1 1234 1234 0 -1 0", false);
    check("D uninterruptible", "1234 (weston) D 1 1234 1234 0 -1 0", false);
    check("T stopped", "1234 (weston) T 1 1234 1234 0 -1 0", false);
    check("t tracing stop", "1234 (weston) t 1 1234 1234 0 -1 0", false);
    check("I idle", "1234 (weston) I 1 1234 1234 0 -1 0", false);
    check("state at end of data", "1234 (weston) S", true);
    check("dead state at end of data", "1234 (weston) Z", true);
    check("state then tab", "1234 (weston) S\t1 1234", false);

    // comm may contain spaces and parentheses: only the LAST ')' ends it.
    check("comm with spaces", "1234 (a process name) S 1 1234 1234 0 -1 0", false);
    check("comm with parens", "1234 ((weird) name)) Z 1 1234 1234 0 -1 0", true);
    check("comm with paren then live", "1234 (x) y) S 1 1234 1234 0 -1 0", false);

    // Empty / malformed data: unknown must be treated as dead.
    check("empty", "", true);
    check("no parenthesis", "1234 weston S 1", true);
    check("parenthesis but no state", "1234 (weston)", true);
    check("parenthesis + spaces only", "1234 (weston)    ", true);
    check("garbage", "\x01\x02not a stat line", true);
    check("unknown state ?", "1234 (weston) ? 1", true);
    check("invalid state Q", "1234 (weston) Q 1", true);
    check("state followed by x (Sx)", "1234 (weston) Sx 1", true);
    check("zombie with bad delimiter", "1234 (weston) Zx 1", true);

    QTextStream(stdout) << (failures == 0 ? "ALL PASSED\n" : "FAILURES\n");
    return failures == 0 ? 0 : 1;
}
