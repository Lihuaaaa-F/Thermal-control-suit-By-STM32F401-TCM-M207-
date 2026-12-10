#!/bin/bash
# exp_elec.sh — 编并跑临时实验 exp_elec_sched.c（与 run_m207_tests.sh 的 m207core 同一套源文件与编译器；不进门禁）。
set -u
cd /d/Espressif/ws/tcs/esp32 || exit 1
OUT=build/tests_m207
mkdir -p "$OUT"
VARS64='C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
cmd_line='cl /nologo /W3 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST /I..\..\components\tcs_m207\include /I..\..\components\tcs_tmp117\include /I..\..\components\tcs_fan\include /I..\..\components\tcs_core /I..\..\components\tcs_link\include /I..\..\components\tcs_link /I..\..\components\tcs_web\include /I..\..\components\tcs_core\include'
for s in tests/exp_elec_sched.c components/tcs_m207/m207_core.c components/tcs_m207/m207_proto.c components/tcs_core/control.c components/tcs_core/pump_policy.c components/tcs_core/control_manual.c components/tcs_core/param_registry.c components/tcs_core/post_pure.c components/tcs_link/proto.c; do
    cmd_line="$cmd_line \"$(cygpath -w "$PWD/$s")\""
done
cmd_line="$cmd_line /Fe:exp_elec_sched.exe"
{
    echo '@echo off'
    echo "call \"$VARS64\" >nul 2>&1"
    echo "cd /d \"$(cygpath -w "$PWD/$OUT")\""
    echo "$cmd_line"
    echo 'exit /b %ERRORLEVEL%'
} > "$OUT/exp_compile.bat"
if ! cmd //c "$(cygpath -w "$PWD/$OUT")\\exp_compile.bat" > "$OUT/exp_cl.log" 2>&1; then
    echo "COMPILE FAIL"; tail -20 "$OUT/exp_cl.log" | cut -c1-200; exit 1
fi
tail -3 "$OUT/exp_cl.log" | cut -c1-160
"./$OUT/exp_elec_sched.exe"
