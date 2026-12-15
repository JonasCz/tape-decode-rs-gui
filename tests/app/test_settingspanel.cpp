// Settings panel: changed count, "Changed Only" filter, copy text / command
// line; inverted and machine-level settings; tape profile names (System +
// Format); presets.
#include <QCheckBox>
#include <QComboBox>
#include <QJsonDocument>
#include <QLabel>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTabWidget>
#include <QtTest>
#include <QToolButton>

#include "app/profiles.h"
#include "engine/tdcore.h"
#include "settings/preferencesdialog.h"
#include "settings/settingsmodel.h"
#include "settings/settingspanel.h"
#include "settings/spinboxes.h"
#include "settings/stageoptions.h"
#include "stages/chromastage.h"

class SettingsPanelTest : public QObject
{
    Q_OBJECT
private slots:
    void changedCountAndText()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        QCOMPARE(p.changedCount(), 0);
        QVERIFY(p.changedSettingsText().isEmpty());
        m.setValue(QStringLiteral("sharpness"), 20);
        m.setValue(QStringLiteral("no_comb"), true);
        QCOMPARE(p.changedCount(), 2);
        const QString text = p.changedSettingsText();
        QVERIFY2(text.contains(QStringLiteral("Sharpness: 20")), qPrintable(text));
        // no_comb = true is shown as its positive: "Chroma comb" off.
        QVERIFY2(text.contains(QStringLiteral("Chroma comb: Off")), qPrintable(text));
        QCOMPARE(text.count(QLatin1Char('\n')), 1);
        m.reset(QStringLiteral("sharpness"));
        QCOMPARE(p.changedCount(), 1);
    }
    void resetButtons()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        const QString key = QStringLiteral("sharpness");
        QToolButton *reset = nullptr;
        for (QToolButton *b : p.findChildren<QToolButton *>())
            if (b->property("tdgui_key").toString() == key)
                reset = b;
        QVERIFY(reset);
        QVERIFY(!reset->isEnabled()); // at the default
        m.setValue(key, 20);
        QVERIFY(reset->isEnabled());
        reset->click();
        QVERIFY(m.isDefault(key));
        QVERIFY(!reset->isEnabled());
        QCOMPARE(p.changedCount(), 0);
    }
    void commandLine()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        m.setValue(QStringLiteral("sharpness"), 20);
        m.setValue(QStringLiteral("no_comb"), true);
        m.setValue(QStringLiteral("cafc"), false);
        m.setValue(QStringLiteral("level_adjust"), -0.2);
        m.setValue(QStringLiteral("chroma_gain"), 1.5); // GUI-only
        QString c = p.commandLineText();
        QVERIFY2(c.contains(QStringLiteral("--profile <profile>")), qPrintable(c));
        QVERIFY(c.contains(QStringLiteral("<input>")));
        p.setCommandContext(QStringLiteral("PAL_VHS"), QStringLiteral("u8"), 40, QStringLiteral("/tmp/a b.u8"));
        c = p.commandLineText();
        QVERIFY2(c.contains(QStringLiteral("--profile PAL_VHS")), qPrintable(c));
        QVERIFY(c.contains(QStringLiteral("--input-format u8")));
        QVERIFY(c.contains(QStringLiteral("--frequency 40")));
        QVERIFY(c.contains(QStringLiteral("--sharpness 20")));
        QVERIFY(c.contains(QStringLiteral("--no-comb")));
        QVERIFY(c.contains(QStringLiteral("--cafc=false")));
        QVERIFY(c.contains(QStringLiteral("--level-adjust=-0.2")));
        QVERIFY(c.contains(QStringLiteral("'/tmp/a b.u8'")));
        QVERIFY2(c.contains(QStringLiteral("\n# ")) && c.contains(QStringLiteral("Chroma gain")), qPrintable(c));
        QVERIFY(!c.contains(QStringLiteral("--chroma-gain")));
        // Profile tuning: no flag, a comment.
        m.setValue(QStringLiteral("video_lpf_freq"), 4805000.0);
        c = p.commandLineText();
        QVERIFY(!c.contains(QStringLiteral("--video-lpf-freq")));
        QVERIFY2(c.contains(QStringLiteral("--profile-file")), qPrintable(c));
    }
    void vhsDecodeParamsImport()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        m.setValue(QStringLiteral("deemph_q"), 0.3); // not in the file: back to the profile's
        const QJsonObject file = QJsonDocument::fromJson(R"({"rf_params": {
            "deemph_gain": 13.0, "deemph_mid": 273755.82, "nonlinear_bandpass_order": 1,
            "nonlinear_scaling_1": null, "nonlinear_static_factor": 0.0, "use_sub_deemphasis": true,
            "video_custom_luma_filters": [{"type": "highshelf", "gain": 4.0, "midfreq": 2000000, "q": 0.5}],
            "video_lpf_supergauss": false, "chroma_rotation": [2, 0], "video_bpf_high": null,
            "video_eq": {"loband": {"corner": 2620000.0, "order_limit": 20, "transition": 500000.0}},
            "deemph_tau": 1e-6}, "sys_params": {"ire0": 3400000, "fsc_mhz": 4.43}})").object();
        QJsonObject s;
        QStringList ignored;
        QVERIFY(profiles::vhsDecodeParamsToSettings(file, m, &s, &ignored, nullptr));
        m.setValues(s);
        QCOMPARE(m.value(QStringLiteral("deemph_gain")).toDouble(), 13.0);
        QCOMPARE(m.value(QStringLiteral("deemph_mid")).toDouble(), 273755.82);
        QVERIFY(m.isDefault(QStringLiteral("deemph_q")));
        QCOMPARE(m.value(QStringLiteral("nonlinear_bandpass_order")).toInt(), 1);
        QCOMPARE(m.value(QStringLiteral("nonlinear_scaling_1")).toDouble(), 1.0);
        QCOMPARE(m.value(QStringLiteral("video_lpf_supergauss")).toBool(), false);
        QCOMPARE(m.value(QStringLiteral("use_sub_deemphasis")).toBool(), true);
        QCOMPARE(m.value(QStringLiteral("chroma_rotation")).toString(), QStringLiteral("2, 0"));
        QCOMPARE(m.value(QStringLiteral("video_bpf_high")).toDouble(), 0.0);
        QCOMPARE(m.value(QStringLiteral("video_eq_loband_order_limit")).toInt(), 20);
        QCOMPARE(m.value(QStringLiteral("ire0")).toDouble(), 3400000.0);
        QVERIFY(m.value(QStringLiteral("video_custom_luma_filters")).toString().contains(QStringLiteral("highshelf")));
        QCOMPARE(ignored, (QStringList{QStringLiteral("deemph_tau"), QStringLiteral("sys_params.fsc_mhz")}));
        QString err;
        QVERIFY(!profiles::vhsDecodeParamsToSettings(QJsonObject{{"rf_params", 1}}, m, &s, &ignored, &err));
    }
    void subDeemphasisFollowsTheProfile()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        const QString key = QStringLiteral("subdeemp");
        QVERIFY(m.isEnabled(key));
        m.setProfileDefaults(QJsonObject{{"use_sub_deemphasis", true}}); // e.g. S-VHS
        QVERIFY(!m.isEnabled(key));
        QVERIFY(m.effectiveFlag(key));
        QVERIFY(m.disabledReason(key).contains(QStringLiteral("Sub de-emphasis in profile")));
        m.setValue(QStringLiteral("use_sub_deemphasis"), false); // overridden off: the option decides
        QVERIFY(m.isEnabled(key));
        QVERIFY(!m.effectiveFlag(key));
        m.setProfileDefaults(QJsonObject{{"use_sub_deemphasis", false}});
        m.setValue(QStringLiteral("use_sub_deemphasis"), true);
        QVERIFY(!m.isEnabled(key));
    }
    // NTSC NN Transform 3D: offered exactly when this build has ONNX Runtime; the
    // preview's "2D chroma decoder" replaces it with ntsc2d.
    void nnChromaDecoderChoice()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        const SettingDef *d = m.def(QStringLiteral("chroma_decoder"));
        QVERIFY(d);
        QCOMPARE(d->choices.size(), d->choiceLabels.size());
        const bool haveNn = ChromaStage::isDecoderAvailable(QStringLiteral("nntsc3d"));
        QCOMPARE(haveNn, LDCHROMA_HAS_ONNX != 0);
        QCOMPARE(d->choices.contains(QStringLiteral("nntsc3d")), haveNn);
        QCOMPARE(d->help.contains(QStringLiteral("Not available in this build")), !haveNn);
        QVERIFY(d->choices.contains(QStringLiteral("ntsc3d")));

        VideoParams vp;
        vp.system = vp.colorSystem = QStringLiteral("NTSC");
        m.setValue(QStringLiteral("chroma_decoder"), QStringLiteral("nntsc3d"));
        QCOMPARE(stageoptions::chroma(m, vp, false).decoder, QStringLiteral("nntsc3d"));
        m.setValue(QStringLiteral("preview_chroma_2d"), true);
        QCOMPARE(stageoptions::chroma(m, vp, true).decoder, QStringLiteral("ntsc2d"));
        QCOMPARE(stageoptions::chroma(m, vp, false).decoder, QStringLiteral("nntsc3d"));
    }
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true); // presets go to a test folder
    }
    // Negative options ("no_comb") are ticked when the value is false.
    void invertedCheckBoxes()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        const SettingDef *d = m.def(QStringLiteral("no_comb"));
        QVERIFY(d && d->invert);
        QCOMPARE(d->label, QStringLiteral("Chroma comb"));
        QCheckBox *box = nullptr;
        for (QCheckBox *b : p.findChildren<QCheckBox *>())
            if (b->property("tdgui_key").toString() == QLatin1String("no_comb"))
                box = b;
        QVERIFY(box);
        QVERIFY(box->isChecked()); // default false = comb on
        box->setChecked(false);
        QCOMPARE(m.value(QStringLiteral("no_comb")).toBool(), true);
        m.reset(QStringLiteral("no_comb"));
        QVERIFY(box->isChecked());
        QVERIFY(p.commandLineText().isEmpty() == false);
        m.setValue(QStringLiteral("no_comb"), true);
        QVERIFY(p.commandLineText().contains(QStringLiteral("--no-comb"))); // the CLI is unchanged
    }
    // A profile without colour forces the preview and export luma-only: shown
    // ticked and greyed, the user's own choice untouched and restored afterwards.
    void forcedValuesShownAndRestored()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        auto boxFor = [&](const char *key) {
            for (QCheckBox *b : p.findChildren<QCheckBox *>())
                if (b->property("tdgui_key").toString() == QLatin1String(key))
                    return b;
            return static_cast<QCheckBox *>(nullptr);
        };
        QCheckBox *prev = boxFor("preview_luma_only");
        QVERIFY(prev);
        QVERIFY(!boxFor("skip_chroma")); // merged into preview_luma_only
        VideoParams vp;
        vp.system = vp.colorSystem = QStringLiteral("NTSC");
        QVERIFY(!prev->isChecked());
        QVERIFY(prev->isEnabled());
        m.setContext(QStringLiteral("PAL"), false);
        QVERIFY(!prev->isEnabled());
        QVERIFY(prev->isChecked());
        QVERIFY(!m.flag(QStringLiteral("preview_luma_only"))); // not persisted as the user's choice
        QVERIFY(m.isDefault(QStringLiteral("preview_luma_only")));
        m.setContext(QStringLiteral("PAL"), true);
        QVERIFY(prev->isEnabled());
        QVERIFY(!prev->isChecked());
        QVERIFY(!stageoptions::chroma(m, vp, true).blackAndWhite);
        m.setValue(QStringLiteral("preview_luma_only"), true);
        QVERIFY(stageoptions::chroma(m, vp, true).blackAndWhite);
        QVERIFY(!stageoptions::chroma(m, vp, false).blackAndWhite); // not the export's
        // The user's own choice returns.
        m.setContext(QStringLiteral("PAL"), false);
        m.setContext(QStringLiteral("PAL"), true);
        QVERIFY(prev->isChecked() && prev->isEnabled());
    }
    // The old "Luma-only decode" (skip_chroma) becomes luma-only preview and export.
    void skipChromaMigrated()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        m.setValues(QJsonObject{{"skip_chroma", true}});
        QVERIFY(m.flag(QStringLiteral("preview_luma_only")));
        QVERIFY(m.flag(QStringLiteral("export_luma_only")));
        QVERIFY(!m.flag(QStringLiteral("skip_chroma")));
        SettingsModel n;
        n.loadBuiltinSchemas();
        n.setValue(QStringLiteral("skip_chroma"), true); // script --set
        QVERIFY(n.flag(QStringLiteral("preview_luma_only")) && n.flag(QStringLiteral("export_luma_only")));
        QVERIFY(!n.flag(QStringLiteral("skip_chroma")));
    }
    // Machine-level settings: not in the panel, presets or Reset All.
    void machineSettings()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        for (const QString &key : {QStringLiteral("export_ffmpeg_path"), QStringLiteral("decode_threads"),
                                   QStringLiteral("export_chroma_threads"), QStringLiteral("export_ffmpeg_threads"),
                                   QStringLiteral("playback_buffer_seconds"),
                                   QStringLiteral("export_min_free_gb"), QStringLiteral("frame_cache_mode"),
                                   QStringLiteral("frame_cache_ram_mb"), QStringLiteral("frame_cache_disk_mb"),
                                   QStringLiteral("frame_cache_dir")})
            QVERIFY2(m.isMachine(key), qPrintable(key));
        QVERIFY(!m.isMachine(QStringLiteral("sharpness")));
        for (QWidget *w : p.findChildren<QWidget *>())
            QVERIFY(w->property("tdgui_key").toString() != QLatin1String("decode_threads"));
        m.setValue(QStringLiteral("decode_threads"), 8);
        m.setValue(QStringLiteral("sharpness"), 5);
        QCOMPARE(p.changedCount(), 1);
        QVERIFY(!m.presetValues().contains(QStringLiteral("decode_threads")));
        QVERIFY(m.machineValues().contains(QStringLiteral("decode_threads")));
        QVERIFY(m.allValues().contains(QStringLiteral("decode_threads"))); // projects / job specs keep them
        m.resetAll();
        QVERIFY(m.isDefault(QStringLiteral("sharpness")));
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 8);
        // Locked (MainWindow): projects and presets do not change them; setValue does.
        m.setMachineValuesLocked(true);
        m.setValues(QJsonObject{{"decode_threads", 2}, {"sharpness", 7}});
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 8);
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 7);
        m.setValue(QStringLiteral("decode_threads"), 3);
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 3);
        m.resetMachine();
        QVERIFY(m.isDefault(QStringLiteral("decode_threads")));
        // Settings that no longer exist (old projects, presets and jobs) are ignored.
        m.setValues(QJsonObject{{"export_mt_distance", 12}, {"preview_threads", 9}, {"sharpness", 8}});
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 8);
        QVERIFY(!m.allValues().contains(QStringLiteral("export_mt_distance")) && !m.allValues().contains(QStringLiteral("preview_threads")));
    }
    // Preferences: the frame cache mode is a combo box; only its limit (and
    // the folder for Disk) are enabled.
    void preferencesFrameCache()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        PreferencesDialog d(&m);
        QComboBox *mode = nullptr;
        QWidget *ram = nullptr, *disk = nullptr, *dir = nullptr;
        for (QWidget *w : d.findChildren<QWidget *>()) {
            if (w->accessibleName() == m.def(QStringLiteral("frame_cache_mode"))->label)
                mode = qobject_cast<QComboBox *>(w);
            else if (w->accessibleName() == m.def(QStringLiteral("frame_cache_ram_mb"))->label)
                ram = w;
            else if (w->accessibleName() == m.def(QStringLiteral("frame_cache_disk_mb"))->label)
                disk = w;
            else if (w->accessibleName() == m.def(QStringLiteral("frame_cache_dir"))->label)
                dir = w;
        }
        QVERIFY(mode && ram && disk && dir);
        QCOMPARE(mode->currentData().toString(), QStringLiteral("ram"));
        QVERIFY(ram->isEnabled() && !disk->isEnabled() && !dir->isEnabled());
        m.setValue(QStringLiteral("frame_cache_mode"), QStringLiteral("disk"));
        QCOMPARE(mode->currentData().toString(), QStringLiteral("disk"));
        QVERIFY(!ram->isEnabled() && disk->isEnabled() && dir->isEnabled());
        mode->setCurrentIndex(mode->findData(QStringLiteral("ram")));
        emit mode->activated(mode->currentIndex());
        QCOMPARE(m.value(QStringLiteral("frame_cache_mode")).toString(), QStringLiteral("ram"));
        QCOMPARE(m.value(QStringLiteral("frame_cache_ram_mb")).toInt(), 2048);
    }
    // Preferences: one tab per section, every machine-level setting on one of
    // them; "Frames decoded ahead" is gone (Buffer before playing is the one
    // buffer).
    void preferencesTabs()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        QVERIFY(!m.def(QStringLiteral("preview_cache_frames")));
        PreferencesDialog d(&m);
        auto *tabs = d.findChild<QTabWidget *>(QStringLiteral("preferencesTabs"));
        QVERIFY(tabs);
        QStringList titles;
        for (int i = 0; i < tabs->count(); ++i)
            titles << tabs->tabText(i);
        QCOMPARE(titles.mid(0, 4), (QStringList{QStringLiteral("Preview && Playback"), QStringLiteral("Frame Cache"),
                                                QStringLiteral("Project"), QStringLiteral("Export")}));
        for (const SettingDef &def : m.defs()) {
            if (!def.machine)
                continue;
            QWidget *editor = nullptr;
            for (QWidget *w : d.findChildren<QWidget *>())
                if (w->accessibleName() == def.label)
                    editor = w;
            QVERIFY2(editor, qPrintable(def.key));
            bool onTab = false;
            for (int i = 0; i < tabs->count(); ++i)
                onTab = onTab || tabs->widget(i)->isAncestorOf(editor);
            QVERIFY2(onTab, qPrintable(def.key));
        }
        auto *buffer = d.findChild<QWidget *>(QStringLiteral("preferencesPage_preview"));
        QVERIFY(buffer);
        QVERIFY(d.width() >= 520);
    }
    void groupsInPipelineOrder()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        const QStringList g = m.groups();
        const QStringList want{QStringLiteral("rf_demod"), QStringLiteral("profile_rf"), QStringLiteral("profile_luma"),
                               QStringLiteral("profile_chroma"), QStringLiteral("profile_levels"), QStringLiteral("sync_tbc"), QStringLiteral("chroma_decode"),
                               QStringLiteral("dropouts"), QStringLiteral("dropout_correction"), QStringLiteral("chroma_decoder"),
                               QStringLiteral("framing"), QStringLiteral("output"), QStringLiteral("preview"),
                               QStringLiteral("export"), QStringLiteral("audio")};
        int last = -1;
        for (const QString &k : want) {
            const int i = int(g.indexOf(k));
            QVERIFY2(i > last, qPrintable(k));
            last = i;
        }
        QCOMPARE(SettingsModel::groupLabel(QStringLiteral("sync_tbc")), QStringLiteral("Sync & Time Base"));
    }
    void valueTexts()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("notch")), 1.4), QStringLiteral("1.4 MHz"));
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("notch")), QJsonValue()), QStringLiteral("Off"));
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("cafc")), QJsonValue()), QStringLiteral("Auto"));
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("chroma_trap")), true), QStringLiteral("On"));
        QCOMPARE(m.changeSummary(QJsonObject{}, QJsonObject{{"sharpness", 10}, {"cafc", false}}),
                 QStringLiteral("Sharpness = 10, Chroma AFC = Off"));
        QCOMPARE(m.changeSummary(QJsonObject{{"sharpness", 10}}, QJsonObject{{"sharpness", 10}}), QString());
        TrimmedDoubleSpinBox spin;
        spin.setDecimals(4);
        spin.setRange(0, 100);
        spin.setSuffix(QStringLiteral(" MHz"));
        spin.setValue(20);
        QCOMPARE(spin.text(), QStringLiteral("20 MHz"));
        spin.setValue(28.636);
        QCOMPARE(spin.text(), QStringLiteral("28.636 MHz"));
        QCOMPARE(TrimmedDoubleSpinBox::decimalsFor(0.05), 2);
        QCOMPARE(TrimmedDoubleSpinBox::decimalsFor(1), 0);
    }
    // Tape profile IDs as System + Format.
    void tapeProfileNames()
    {
        struct Case
        {
            const char *id, *system, *format, *family;
        };
        const Case cases[] = {
            {"PAL_VHS", "PAL", "VHS", "VHS"},
            {"PAL_VHS_LP", "PAL", "VHS (LP)", "VHS"},
            {"NTSC_HI8_EP", "NTSC", "Hi8 (EP)", "Hi8"},
            {"PAL_SVHS_ET", "PAL", "S-VHS ET", "S-VHS"},
            {"PAL_UMATIC_HI", "PAL", "U-matic (High Band)", "U-matic"},
            {"PAL_UMATIC_SP", "PAL", "U-matic SP", "U-matic"},
            {"MESECAM_VHS", "MESECAM", "VHS", "VHS"},
            {"MPAL_VHS_EP", "PAL-M", "VHS (EP)", "VHS"},
            {"NLINHA_VHS_LP", "PAL-N", "VHS (LP)", "VHS"},
            {"SECAM_VHS", "SECAM", "VHS", "VHS"},
            {"405_BETAMAX", "405-line", "Betamax", "Betamax"},
            {"819_QUADRUPLEX", "819-line", "Quadruplex", "Quadruplex"},
            {"PAL_VIDEO2000_VP", "PAL", "Video 2000 (VP)", "Video 2000"},
            {"NTSC_BETAMAX_HIFI", "NTSC", "Betamax HiFi", "Betamax"},
            {"NTSC_SUPERBETA", "NTSC", "SuperBeta", "SuperBeta"},
            {"NTSC_VHD", "NTSC", "VHD", "VHD"},
            {"PAL_EIAJ", "PAL", "EIAJ", "EIAJ"},
            {"PAL_VCR_LP", "PAL", "VCR (LP)", "VCR"},
            {"PAL_TYPEB", "PAL", "1\" Type B", "1\" Type B"},
            {"NTSC_TYPEC", "NTSC", "1\" Type C", "1\" Type C"},
        };
        for (const Case &c : cases) {
            const profiles::TapeInfo t = profiles::describe(QString::fromUtf8(c.id));
            QCOMPARE(t.system, QString::fromUtf8(c.system));
            QCOMPARE(t.format, QString::fromUtf8(c.format));
            QCOMPARE(t.family, QString::fromUtf8(c.family));
            QVERIFY2(t.known, c.id);
        }
        // Unknown IDs still get a system and a format.
        const profiles::TapeInfo u = profiles::describe(QStringLiteral("ZZ_NEWTAPE_XP"));
        QCOMPARE(u.system, QStringLiteral("ZZ"));
        QVERIFY(u.format.startsWith(QStringLiteral("Newtape")));
        QVERIFY(!u.known);
        QCOMPARE(profiles::describe(QStringLiteral("WEIRD")).format, QStringLiteral("WEIRD"));
        QCOMPARE(profiles::tapeDisplayName(QStringLiteral("PAL_VHS_LP")), QStringLiteral("PAL VHS (LP)"));
        QCOMPARE(profiles::tapeDisplayName(QStringLiteral("/x/my.json")), QStringLiteral("my.json"));

        // Every built-in profile is recognised and has its own System + Format.
        const QStringList ids = td::profileNames();
        QVERIFY(ids.size() > 20);
        QSet<QString> seen;
        for (const QString &id : ids) {
            const profiles::TapeInfo t = profiles::describe(id);
            QVERIFY2(t.known, qPrintable(id));
            const QString pair = t.system + QLatin1Char('|') + t.format;
            QVERIFY2(!seen.contains(pair), qPrintable(pair));
            seen.insert(pair);
        }
        const QStringList systems = profiles::systems(ids);
        QCOMPARE(systems.value(0), QStringLiteral("PAL"));
        QCOMPARE(systems.value(1), QStringLiteral("NTSC"));
        QCOMPARE(profiles::formats(QStringLiteral("PAL"), ids).first().format, QStringLiteral("VHS"));

        // System change: keep the format, else the family, else VHS.
        QString note;
        QCOMPARE(profiles::pickForSystem(QStringLiteral("NTSC"), QStringLiteral("PAL_HI8_LP"), ids, &note), QStringLiteral("NTSC_HI8_LP"));
        QVERIFY(note.isEmpty());
        QCOMPARE(profiles::pickForSystem(QStringLiteral("NTSC"), QStringLiteral("PAL_VIDEO2000_VP"), ids, &note), QStringLiteral("NTSC_VHS"));
        QVERIFY(!note.isEmpty());
        QCOMPARE(profiles::pickForSystem(QStringLiteral("MESECAM"), QStringLiteral("PAL_VHS_EP"), ids, &note), QStringLiteral("MESECAM_VHS"));
        QVERIFY(note.contains(QStringLiteral("VHS (EP)")));
        QCOMPARE(profiles::pickForSystem(QStringLiteral("405-line"), QStringLiteral("PAL_VHS"), ids, &note), QStringLiteral("405_BETAMAX"));
    }
    void presets()
    {
        QDir(profiles::presetDir()).removeRecursively();
        SettingsModel m;
        m.loadBuiltinSchemas();
        QWidget window;
        profiles::PresetController c(&m, &window);
        c.setTapeProfile(QStringLiteral("PAL_VHS"));
        QCOMPARE(c.displayName(), QStringLiteral("Default"));
        m.setValue(QStringLiteral("sharpness"), 20);
        QVERIFY(c.isModified());
        QCOMPARE(c.combo()->currentText(), QStringLiteral("Default (Modified)"));
        m.setValue(QStringLiteral("decode_threads"), 9); // machine-level: no effect on presets
        profiles::Preset p;
        p.base = QStringLiteral("NTSC_VHS");
        p.settings = QJsonObject{{"sharpness", 30}, {"decode_threads", 1}};
        QVERIFY(profiles::savePresetFile(profiles::presetPath(QStringLiteral("Test preset")), p, nullptr));
        QSignalSpy tape(&c, &profiles::PresetController::tapeProfileRequested);
        c.selectPreset(QStringLiteral("Test preset"));
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 30);
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 9);
        QCOMPARE(tape.size(), 1);
        QCOMPARE(tape.first().first().toString(), QStringLiteral("NTSC_VHS"));
        QVERIFY(c.isModified()); // the tape profile is still PAL_VHS
        c.setTapeProfile(QStringLiteral("NTSC_VHS"));
        QVERIFY(!c.isModified());
        QCOMPARE(c.combo()->currentText(), QStringLiteral("Test preset"));
        m.setValue(QStringLiteral("sharpness"), 31);
        QCOMPARE(c.displayName(), QStringLiteral("Test preset (Modified)"));
        c.revertToSaved();
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 30);
        QVERIFY(!c.isModified());
        c.selectPreset(QString()); // Default: everything at its default
        QVERIFY(m.isDefault(QStringLiteral("sharpness")));
        QVERIFY(!c.isModified());
        QCOMPARE(profiles::legacyPresetName(QStringLiteral("user:Old")), QStringLiteral("Old"));
        QVERIFY(profiles::legacyPresetName(QStringLiteral("PAL_VHS")).isEmpty());
        QDir(profiles::presetDir()).removeRecursively();
    }
};

QTEST_MAIN(SettingsPanelTest)
#include "test_settingspanel.moc"
