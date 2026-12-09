# QNX SIL — Precision Irrigation (Group Error_505)

**SCSE 3143 Ubiquitous Computing · Dr. Dayang Norhayati**
Omar Qaid (A24CS0027) · Garrah Thabit (A24CS4013) · Omar Elnamla (A24CS0026) · Saleh Nabil (A24CS0028)

This is a Software-in-the-Loop (SIL) model of an IoT rice-irrigation controller running on the QNX Neutrino RTOS. It reproduces two concurrency hazards on the shared `gate_pump_state`, then resolves them with QNX mechanisms:

| Hazard | Baseline (`--mode=baseline`) | Resolved (`--mode=resolved`) |
|---|---|---|
| Race condition | `irrigation_sched` does a read-modify-write without the lock, so `gate_ctrl` updates are lost | Every write goes through one mutex |
| Priority inversion | The lock is a plain semaphore. `telemetry_agg` (prio 20) holds it, `fault_injector` (prio 40) takes the CPU, and `gate_ctrl` (prio 60) misses its 20 ms deadline | Process-shared mutex with `PTHREAD_PRIO_INHERIT`: the lock holder is boosted to 60 |

## Files

```
src/common.h                  shared definitions: priorities, periods, shared memory, messages
src/common.c                  timing, calibrated CPU work, statistics, CRC32, lock helpers
src/sensor_node.c             P1: gate_ctrl, watchdog, level_sensor, field_env, irrigation_sched
src/ipc_security_broker.c     P2: name_attach + MsgReceive server, token + CRC32 check, pulses
src/telemetry_genai_client.c  P3: telemetry_agg, udp_bridge, fault_injector, alert_listener
Makefile                      builds all three programs with qcc
run_demo.sh                   runs one full experiment + tracelogger on the target
results/                      the run's output (console, CSV, .kev)
```

---

## دليل التشغيل خطوة بخطوة (للمبتدئين)

### الخطوة 1: حساب QNX والترخيص (مرة وحدة)
1. سجّل حساب myQNX في موقع qnx.com.
2. اطلب **ترخيص غير تجاري مجاني** (Non-Commercial / QNX Everywhere). هذا الترخيص مخصص للطلاب والتعلّم.
3. نزّل **QNX Software Center** وثبّته.
4. من داخل البرنامج ثبّت **QNX SDP 8.0** (أو 7.1 إذا عندكم ترخيصها).

### الخطوة 2: جهاز QNX افتراضي (الـ target)
أسهل طريقة هي VS Code:
1. ثبّت VS Code، ومنه ثبّت إضافة **QNX Toolkit**.
2. اضغط `Ctrl+Shift+P` واكتب `QNX: Create New QNX Virtual Machine`، واختر QEMU أو VirtualBox أو VMware.
3. شغّل الجهاز. اكتب `ifconfig` في الـ terminal حقه عشان تعرف الـ IP.

> أسماء القوائم ممكن تختلف شوي حسب نسخة الإضافة. على Linux تقدرون تستخدمون الأمر `mkqnximage` بدل كذا.
> في الصور الافتراضية غالباً يكون فيه مستخدم `root` ومستخدم `qnxuser`. شغّلوا البرامج كـ `root` لأن `tracelogger` يحتاج صلاحية root.

### الخطوة 3: البناء على جهازك (Windows)
1. افتح **Command Prompt**.
2. حمّل بيئة QNX:
   ```
   C:\Users\<اسمك>\qnx800\qnxsdp-env.bat
   ```
3. ادخل مجلد المشروع:
   ```
   cd "...\QNX_SIL_Error505"
   ```
4. ابنِ المشروع:
   ```
   make
   ```

إذا نجح البناء بتطلع لك ثلاثة ملفات: `sensor_node` و`ipc_security_broker` و`telemetry_genai_client`.

### الخطوة 4: انسخ الملفات للجهاز الافتراضي
انسخ الملفات الثلاثة ومعها `run_demo.sh` لمجلد في الـ target. تقدرون تسوونها بطريقتين:
- من VS Code، من خيار نقل الملفات في QNX Toolkit
- بـ `scp`:

```
scp sensor_node ipc_security_broker telemetry_genai_client run_demo.sh root@<IP>:/tmp/sil/
```

### الخطوة 5: التشغيل (سجّلوا الشاشة هنا عشان الفيديو)
على الـ target:

```
cd /tmp/sil
chmod +x sensor_node ipc_security_broker telemetry_genai_client
sh run_demo.sh baseline
sh run_demo.sh resolved
```

كل تشغيل ياخذ حوالي 35 ثانية، ويطبع الأشياء هذي:
- سطر `DEADLINE MISS` لما يتأخر `gate_ctrl` (في baseline)
- سطر `[status t=..s]` كل 5 ثواني
- **جدول ملخص** في النهاية

### الخطوة 6: الأرقام في الشرائح
الأرقام تاخذونها من جدول الملخص اللي يطلع في نهاية كل تشغيل، أو من الملف `results/console_<mode>.txt`.

**شريحة 13 (Baseline):**

| الخانة في الشريحة | من وين تاخذها |
|---|---|
| gate_ctrl worst response | عمود `worst(ms)` في سطر `gate_ctrl` |
| Deadline misses `[__] / [__]` | عمود `misses` / عمود `jobs` |
| Lost gate updates | السطر `lost gate updates ... X of Y writes` |

**شريحة 14 (Resolved):** نفس الخانات، لكن من تشغيل `resolved`.

**شريحة 15 (الجدول):** عمود `worst(ms)` لهذي المهام في التشغيلين:
- `gate_ctrl`
- `level_sensor`
- `watchdog`
- `ipc_broker` (من ملخص الـ broker)

**المتوقع تقريباً لتشغيل 30 ثانية:**
- **baseline:**
  - `gate_ctrl` أسوأ زمن استجابة حوالي 23–27 ms
  - حوالي 30 deadline miss من 300
  - حوالي 30 تحديث ضايع
- **resolved:**
  - `gate_ctrl` حوالي 3–6 ms
  - 0 deadline miss
  - 0 تحديث ضايع

هذي توقعات بس. **اكتبوا الأرقام الحقيقية اللي تطلع عندكم.**

### الخطوة 7: الـ trace (شريحة 15)
1. انسخ `results/trace_baseline.kev` و`results/trace_resolved.kev` لجهازك.
2. افتحهم في **System Profiler**. موجود في Momentics IDE، أو في QNX Toolkit في VS Code.
3. في تشغيل resolved دوّر على اللحظة اللي ينحجب فيها `gate_ctrl` على الـ mutex. بتلاقي `telemetry_agg` ترتفع أولويته إلى 60.
4. خذ screenshot لهذي اللحظة عشان الشريحة.

### حل المشاكل
| المشكلة | الحل |
|---|---|
| `cannot find -lsocket` وقت البناء | احذف `-lsocket` من سطر `LDLIBS` في الـ Makefile |
| `tracelogger` يرفض الخيارات | اكتب `use tracelogger` عشان تشوف الخيارات الصحيحة في نسختكم، وعدّل السطر في `run_demo.sh` |
| `pthread_setschedparam: Operation not permitted` | شغّل كـ `root` |
| baseline ما يطلع فيه أي deadline miss | تأكد إن الثلاثة برامج شغالة مع بعض، وإن `--inject=all` موجود |
| `start sensor_node first` | شغّلوا عن طريق `run_demo.sh`، لأنه يرتّب تشغيل البرامج |

---

## Git: لازم كل عضو يرفع commits بنفسه

الـ rubric يقيّم توازن الـ commits بين الأعضاء. لازم كل واحد يعمل commit **من حسابه** للجزء اللي يخصه:

| العضو | الملفات |
|---|---|
| Omar Qaid | `src/sensor_node.c` (gate_ctrl, architecture) |
| Omar Elnamla | `src/ipc_security_broker.c`, `Makefile` |
| Saleh Nabil | `src/telemetry_genai_client.c` (fault_injector), `run_demo.sh` |
| Garrah Thabit | `README.md`, `src/common.h`, `results/` (رفع نتائج التشغيل) |

الأوامر لكل عضو:

```
git add <ملفاتك>
git commit -m "Add <part>"
git push
```

بعد كذا صدّروا السجل:

```
git log --stat > git_log.txt
```

وحطّوا الملف `git_log.txt` داخل الـ zip.

## محتوى ملف الـ zip للتسليم
- `src/`
- `Makefile`
- `run_demo.sh`
- `README.md`
- `results/`، وفيه:
  - `console_*.txt`
  - `*.csv`
  - `trace_*.kev`
- `git_log.txt`
