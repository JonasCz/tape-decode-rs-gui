#include "engine/tdcoreloader.h"

#define TDGUI_CORE_DYN_NO_MACROS
#include "tdgui_core_dyn.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>

#if defined(__x86_64__) || defined(_M_X64)
#define TDGUI_X86_64 1
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace tdcore_dyn {

namespace {

struct State {
    Table table{};
    std::unique_ptr<QLibrary> lib;
    QString flavor = QStringLiteral("unloaded");
    QString error;
    bool ok = false;
};

State &state()
{
    static State s;
    return s;
}

#ifdef TDGUI_X86_64
void cpuid(unsigned leaf, unsigned sub, unsigned r[4])
{
#if defined(_MSC_VER)
    int v[4];
    __cpuidex(v, int(leaf), int(sub));
    for (int i = 0; i < 4; ++i)
        r[i] = unsigned(v[i]);
#else
    __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
#endif
}

unsigned long long xgetbv0()
{
#if defined(_MSC_VER)
    return _xgetbv(0);
#else
    unsigned eax, edx;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return (static_cast<unsigned long long>(edx) << 32) | eax;
#endif
}
#endif

QString libraryFileName(const QString &flavor)
{
    const QString base = QStringLiteral("tdgui_core") + (flavor.isEmpty() ? QString() : "_" + flavor);
#if defined(Q_OS_WIN)
    return base + QStringLiteral(".dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("lib") + base + QStringLiteral(".dylib");
#else
    return QStringLiteral("lib") + base + QStringLiteral(".so");
#endif
}

QStringList searchDirs()
{
    const QString app = QCoreApplication::applicationDirPath();
    QStringList dirs{app};
#ifdef Q_OS_MACOS
    dirs << app + QStringLiteral("/../Frameworks");
#endif
#ifdef TDGUI_CORE_BUILD_DIR
    dirs << QStringLiteral(TDGUI_CORE_BUILD_DIR); // build tree (tests, running from elsewhere)
#endif
    return dirs;
}

QString findLibrary(const QString &flavor)
{
    for (const QString &d : searchDirs()) {
        const QString p = QDir(d).filePath(libraryFileName(flavor));
        if (QFileInfo::exists(p))
            return QDir::cleanPath(p);
    }
    return {};
}

bool resolveAll(State &s, QLibrary &lib, QString *missing)
{
    bool ok = true;
#define X(n)                                                                                       \
    s.table.n = reinterpret_cast<decltype(s.table.n)>(lib.resolve(#n));                            \
    if (!s.table.n) {                                                                              \
        *missing = QStringLiteral(#n);                                                             \
        ok = false;                                                                                \
    }
    TDGUI_CORE_FUNCS(X)
#undef X
    return ok;
}

void doLoad(State &s)
{
    // TDGUI_CORE_FLAVOR=v2|v3|native|plain forces a flavour (a test aid); otherwise the fastest
    // flavour this CPU can run, falling back to slower ones when a file is missing.
    QStringList order;
    const QString forced = qEnvironmentVariable("TDGUI_CORE_FLAVOR").trimmed();
    if (!forced.isEmpty()) {
        order << (forced == QLatin1String("plain") ? QString() : forced);
    } else {
        if (cpuSupportsV3())
            order << QStringLiteral("v3");
        order << QStringLiteral("v2") << QString();
    }

    QStringList problems;
    for (const QString &flavor : order) {
        const QString path = findLibrary(flavor);
        if (path.isEmpty())
            continue;
        auto lib = std::make_unique<QLibrary>(path);
        if (!lib->load()) {
            problems << QStringLiteral("%1: %2").arg(path, lib->errorString());
            continue;
        }
        QString missing;
        if (!resolveAll(s, *lib, &missing)) {
            problems << QStringLiteral("%1: function %2 not found").arg(path, missing);
            lib->unload();
            continue;
        }
        s.lib = std::move(lib);
        s.flavor = flavor;
        s.ok = true;
        return;
    }
    s.error = QStringLiteral("The decoder core library (%1) was not found or could not be loaded.")
                  .arg(libraryFileName(order.value(0)));
    if (!problems.isEmpty())
        s.error += QLatin1Char('\n') + problems.join(QLatin1Char('\n'));
    s.error += QStringLiteral("\nSearched: ") + searchDirs().join(QStringLiteral(", "));
}

std::once_flag g_once;

} // namespace

bool cpuSupportsV3()
{
#ifdef TDGUI_X86_64
    // x86-64-v3: AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE, XSAVE (and the OS saving YMM).
    unsigned r[4];
    cpuid(0, 0, r);
    const unsigned maxLeaf = r[0];
    if (maxLeaf < 7)
        return false;
    cpuid(1, 0, r);
    const unsigned ecx1 = r[2];
    const bool fma = ecx1 & (1u << 12), movbe = ecx1 & (1u << 22), xsave = ecx1 & (1u << 26),
               osxsave = ecx1 & (1u << 27), avx = ecx1 & (1u << 28), f16c = ecx1 & (1u << 29);
    if (!(fma && movbe && xsave && osxsave && avx && f16c))
        return false;
    if ((xgetbv0() & 6) != 6) // XMM and YMM state enabled by the OS
        return false;
    cpuid(7, 0, r);
    const unsigned ebx7 = r[1];
    const bool bmi1 = ebx7 & (1u << 3), avx2 = ebx7 & (1u << 5), bmi2 = ebx7 & (1u << 8);
    if (!(bmi1 && avx2 && bmi2))
        return false;
    cpuid(0x80000000u, 0, r);
    if (r[0] < 0x80000001u)
        return false;
    cpuid(0x80000001u, 0, r);
    return r[2] & (1u << 5); // LZCNT (ABM)
#else
    return false;
#endif
}

bool ensureLoaded(QString *error)
{
    State &s = state();
    std::call_once(g_once, [&] { doLoad(s); });
    if (!s.ok && error)
        *error = s.error;
    return s.ok;
}

QString loadedFlavor()
{
    return state().flavor;
}

const Table &table()
{
    QString err;
    if (!ensureLoaded(&err)) {
        std::fprintf(stderr, "%s\n", qPrintable(err));
        std::abort();
    }
    return state().table;
}

}
