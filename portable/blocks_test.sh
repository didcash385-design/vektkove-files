#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
runner="${1:?usage: blocks_test.sh /path/to/vkport}"
work="$(mktemp -d)"
trap 'rm -f "$work/program.vk" "$work/program.vkb" "$work/error" "$work/task.txt"; rmdir "$work"' EXIT

expected="$(printf '15\n1\n3\na\nb\nB\ncaught\n17.5\n0\n8')"
actual="$("$runner" run examples/control_flow.vk)"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected structured control flow output:\n%s\n' "$actual" >&2
    exit 1
fi

printf 'halt\n' > "$work/program.vk"
"$runner" run "$work/program.vk"

awk 'BEGIN { for (i = 0; i < 4096; i++) print "set value " i; print "out $value" }' > "$work/program.vk"
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "4095" ]; then
    printf 'Unexpected large bytecode output:\n%s\n' "$actual" >&2
    exit 1
fi
printf '\034\001' >> "$work/program.vkb"
if "$runner" run "$work/program.vkb" > "$work/error" 2>&1; then
    echo "Expected a truncated instruction after a large program to fail" >&2
    exit 1
fi
grep -F "Truncated operand." "$work/error" >/dev/null

cat > "$work/program.vk" <<'EOF'
scope
jump other
end_scope
scope
label other
out "crossed"
end_scope
EOF
if "$runner" run "$work/program.vk" > "$work/error" 2>&1; then
    echo "Expected a jump into a sibling scope to fail" >&2
    exit 1
fi
grep -F "Control-flow target crosses a scope boundary or try block." "$work/error" >/dev/null

for branch in 'jump other' 'if 1 other' 'leave other'; do
    cat > "$work/program.vk" <<EOF
try first error
$branch
end_try
jump done
label first
out "wrong handler"
jump done
try second error
label other
throw "wrong handler"
end_try
jump done
label second
out "second handler"
label done
EOF
    if "$runner" run "$work/program.vk" > "$work/error" 2>&1; then
        echo "Expected $branch into a sibling try block to fail" >&2
        exit 1
    fi
    grep -F "Control-flow target crosses a scope boundary or try block." "$work/error" >/dev/null
done

cat > "$work/program.vk" <<'EOF'
try outer_fault problem
try inner_fault problem
leave outer_resume
end_try
jump outer_resume
label inner_fault
out "wrong handler"
label outer_resume
out "still in outer"
end_try
jump done
label outer_fault
out "wrong handler"
label done
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "still in outer" ]; then
    printf 'Unexpected nested try exit output:\n%s\n' "$actual" >&2
    exit 1
fi

for operand in 'a\000b' '\377ab'; do
    printf "VK01\034\001\000\000\000\003$operand" > "$work/program.vkb"
    if "$runner" run "$work/program.vkb" 2>"$work/error"; then
        echo "Expected invalid bytecode operand to fail" >&2
        exit 1
    fi
    if ! grep -F "Invalid operand encoding." "$work/error" >/dev/null; then
        cat "$work/error" >&2
        exit 1
    fi
done

printf 'VK01\040\002\000\000\000\0010\000\000\000\007missing' > "$work/program.vkb"
if "$runner" run "$work/program.vkb" 2>"$work/error"; then
    echo "Expected an unknown label on an untaken branch to fail" >&2
    exit 1
fi
if ! grep -F 'Unknown label missing.' "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
call result twice 5
out $result
halt
function twice value
    return (value * 2)
end_function
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "10" ]; then
    printf 'Unexpected forward function call output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function square(value):
    return (value * value)
function combine(left, right):
    if left > right:
        return (square(left) + right)
    return (square(right) + left)
fn identity(value):
    return $value
end_fn
function none():
    return 3
function factorial(value):
    if value <= 1:
        return 1
    return (value * factorial(value - 1))
function log(value):
    out $value
    return $value
function fail():
    throw "unexpected comparison"
result = combine(2, 4)
out $result
out (identity(none()))
out (factorial(6))
ordered = combine(log(1), log(2))
out $ordered
out (2 < 1 < 4)
out (1 < 2 < 3)
out (2 > 3 < fail())
out (0 < log(2) < 3)
EOF
expected="$(printf '18\n3\n720\n1\n2\n5\n0\n1\n0\n2\n1')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected structured function output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled structured function output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function make_counter initial
set count $initial
function increment amount
add count $amount
return $count
end_function
function step
call value $increment 1
return $value
end_function
return $increment
end_function
function make_factorial
function factorial n
if n <= 1:
    return 1
set original $n
subtract n 1
call value $factorial $n
multiply value $original
return $value
end_function
return $factorial
end_function
call counter make_counter 10
call a $counter 2
call b $counter 3
call c $counter 1
out $a
out $b
out $c
call factorial make_factorial
call answer $factorial 6
out $answer
task_start job $counter 4
task_wait task_value $job
out $task_value
EOF
expected="$(printf '12\n15\n16\n720\n20')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected nested function output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled nested function output:\n%s\n' "$actual" >&2
    exit 1
fi
cat > "$work/program.vk" <<'EOF'
function make_adder(start):
    total = start
    function add(value):
        return (total + value)
    return $add
adder = make_adder(5)
call result $adder 8
out $result
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "13" ]; then
    printf 'Unexpected structured nested closure output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "13" ]; then
    printf 'Unexpected compiled structured nested closure output:\n%s\n' "$actual" >&2
    exit 1
fi

printf 'function invalid(value,):\n    return $value\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected a trailing function parameter comma to fail" >&2
    exit 1
fi
if ! grep -F "expected a parameter after ','." "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function increment
    add count 1
    return $count
end_function
function make start
    set count $start
    closure result increment count
    add count 10
    return $result
end_function
function parameter count
    return $count
end_function
function churn
    set i 0
    while i < 600:
        set cycle 0
        closure cycle increment cycle
        add i 1
    return 0
end_function
function invoke_after_churn callable
    call ignored churn
    call answer $callable
    return $answer
end_function
function scoped_factory
    set count 2
    scope
    add count 3
    closure result increment count
    return $result
    end_scope
end_function
function fail_with_scope
    scope
    add count 100
    throw "failure"
    end_scope
end_function
call first make 10
call second make 100
set alias $first
call a $first
call b $alias
call c $second
out $a
out $b
out $c
call d invoke_after_churn $first
out $d
value = $first()
out $value
set count 5
closure shared increment count
add count 4
call d $shared
out $count
scope
    call d $shared
    out $count
end_scope
call d $shared
out $count
closure failing fail_with_scope count
try caught_failure error
call d $failing
end_try
jump after_failure
label caught_failure
out $count
label after_failure
call scoped scoped_factory
call d $scoped
out $d
closure shadow parameter count
call d $shadow 88
out $d
out $count
try bad wrong
call d $shared 1
end_try
jump done
label bad
out "bad arity"
label done
try bad_target wrong
call d $count
end_try
jump finished
label bad_target
out "bad target"
label finished
EOF
expected="$(printf '21\n22\n111\n23\n24\n10\n11\n11\n11\n3\n88\n11\nbad arity\nbad target')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected closure output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled closure output:\n%s\n' "$actual" >&2
    exit 1
fi
cat > "$work/program.vk" <<'EOF'
function noop
return 0
end_function
try caught error
closure result noop missing
end_try
jump done
label caught
out $error
label done
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "Unknown or invalid capture missing." ]; then
    printf 'Unexpected closure capture error:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function increment
add count 1
return $count
end_function
function relay
call value $other
return $value
end_function
function run_pair first second
call a $first
call b $second
out $a
out $b
return $first
end_function
function churn
set i 0
while i < 600:
    set cycle 0
    closure cycle increment cycle
    add i 1
return 0
end_function
set count 0
closure first increment count
set other $first
closure second relay other
task_start job run_pair $first $second
task_wait result $job
set result 0
call ignored churn
task_wait result $job
task_wait alias $job
call a $result
call b $alias
call parent $first
out $a
out $b
out $parent
task_start direct $first
task_wait direct_result $direct
call parent $first
out $direct_result
out $parent
function recursive n
if n <= 0:
    return 0
subtract n 1
call value $self $n
add value 1
return $value
end_function
function nested_call fn
task_start inner $fn 5
task_wait value $inner
return $value
end_function
function invoke_no_args fn
task_start inner $fn
task_wait value $inner
return $value
end_function
function passthrough value
return $value
end_function
function read_saved
task_wait value $saved
return $value
end_function
function wait_task handle
task_wait value $handle
return $value
end_function
function return_task
task_start child passthrough 13
return $child
end_function
function fail_task
throw "snapshot failure"
end_function
function await_task handle
task_wait value $handle
return $value
end_function
function return_handle
task_start child passthrough 12
set saved $child
closure result read_saved saved
return $result
end_function
set self 0
closure self recursive self
task_start nested nested_call $self
task_wait value $nested
out $value
task_start cycle_job passthrough $self
task_wait cycle_result $cycle_job
call value $cycle_result 6
out $value
try bad_arity error
task_start bad $first 1
end_try
jump after_arity
label bad_arity
out "bad arity"
label after_arity
task_start simple_job passthrough 42
set saved $simple_job
closure with_handle read_saved saved
task_start handle_job invoke_no_args $with_handle
task_wait handle_result $handle_job
out $handle_result
task_start passed_handle wait_task $simple_job
task_wait passed_result $passed_handle
out $passed_result
task_start bad_return return_handle
task_wait value $bad_return
task_start invoke_returned invoke_no_args $value
task_wait returned_value $invoke_returned
out $returned_value
task_start task_holder return_task
task_wait returned_task $task_holder
task_wait final_task_value $returned_task
out $final_task_value
task_start failed fail_task
task_start failed_snapshot await_task $failed
try snapshot_error error
task_wait ignored $failed_snapshot
end_try
jump after_snapshot_error
label snapshot_error
out $error
label after_snapshot_error
import ui
function play_audio note
ui_note "piano" $note 0.1
ui_sound "missing-worker-audio.wav"
return $note
end_function
task_start sound_one play_audio 60
task_start sound_two play_audio 64
task_wait note_one $sound_one
task_wait note_two $sound_two
out $note_one
out $note_two
EOF
expected="$(printf '1\n2\n3\n4\n1\n2\n2\n5\n6\nbad arity\n42\n42\n12\n13\nsnapshot failure\n60\n64')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected closure task transfer output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled closure task transfer output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function square value
multiply value $value
return $value
end_function
function invalid
import ui
return 0
end_function
function list_work items
    list_append items 5
    out $items
    return $items
end_function
function nested_task value
    task_start child square $value
    task_wait result $child
    return $result
end_function
function overlap
time_now start
set now $start
while (now - start) < 0.5:
    time_now now
return $start
end_function
task_start first square 7
task_start second square 9
task_wait a $first
task_wait b $second
task_wait again $first
out $a
out $b
out $again
list items
list_append items 1
task_start list_task list_work $items
task_start nested nested_task 4
task_wait updated $list_task
out $items
out $updated
task_wait nested_result $nested
out $nested_result
task_start one overlap
task_start two overlap
task_wait start_one $one
task_wait start_two $two
set difference $start_one
subtract difference $start_two
abs difference
less difference 0.35
out $difference
scope
set first 0
set i 0
while i < 300:
    task_start temporary square $i
    task_wait ignored $temporary
    add i 1
end_scope
task_wait again $first
out $again
task_start bad invalid
try fault error
task_wait result $bad
end_try
jump done
label fault
out $error
label done
EOF
expected="$(printf '49\n81\n49\n[1,5]\n[1]\n[1,5]\n16\n1\n49\nInstruction is not allowed in an isolated task.')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected concurrent task output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled task output:\n%s\n' "$actual" >&2
    exit 1
fi
cat > "$work/program.vk" <<'EOF'
function bad
import ui
end_function
task_start ignored bad
EOF
if "$runner" run "$work/program.vk" > "$work/error" 2>&1; then
    echo "Expected an unawaited task failure to be reported" >&2
    exit 1
fi
grep -F 'Unawaited task failed: Instruction is not allowed in an isolated task.' "$work/error" >/dev/null

cat > "$work/program.vk" <<'EOF'
function capabilities value
ai_config "ollama" "local"
train "text" "isolated knowledge"
train "code" "set value 1"
ai_clear
encode value "gzip+base64"
decode value "base64+gzip"
terminal_echo $value
cite "Author" "Title" 2026 "https://example.test"
return $value
end_function
function unconfigured_ai
ai_ask answer "question"
return $answer
end_function
ai_config "ollama" "parent"
task_start first capabilities "hello"
task_start second capabilities "world"
task_wait a $first
task_wait b $second
out $a
out $b
task_start isolated unconfigured_ai
try ai_fault error
task_wait ignored $isolated
end_try
jump done
label ai_fault
out $error
label done
EOF
expected="$(printf 'hello\nAuthor. (2026). Title. https://example.test\nworld\nAuthor. (2026). Title. https://example.test\nhello\nworld\nConfigure an AI backend before asking questions.')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected worker capability output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled worker capability output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function identity value
return $value
end_function
set i 0
while i < 65:
    task_start pending identity $i
    add i 1
out $i
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "65" ]; then
    printf 'Unexpected task count output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function long_task
set i 0
label task_loop
add i 1
set condition $i
less condition 350000
if $condition task_loop
return $i
end_function
task_start job long_task
task_wait result $job
out $result
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "350000" ]; then
    printf 'Unexpected long task output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function say value
out $value
return $value
end_function
task_start first say "first"
task_start second say "second"
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$(printf 'first\nsecond')" ]; then
    printf 'Unexpected unawaited task output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<EOF
function write_and_read
file_write "$work/task.txt" "worker data"
file_read result "$work/task.txt"
return \$result
end_function
task_start job write_and_read
task_wait result \$job
out \$result
EOF
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "worker data" ]; then
    printf 'Unexpected task file output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function double value
    return (value * 2)
end_function
function sum left right
    return (left + right)
end_function
function fail
    throw "unexpected call"
end_function
answer = sum(double(2), sum(1, 2))
first, second = double(answer), sum(3, 4)
out $answer
out $first
out $second
out (1 or fail())
out (0 and fail())
EOF
expected="$(printf '7\n14\n7\n1\n0')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected expression call output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled expression call output:\n%s\n' "$actual" >&2
    exit 1
fi
printf 'function one value\nreturn $value\nend_function\nresult = one(1,)\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected a trailing function argument comma to fail" >&2
    exit 1
fi
if ! grep -F "expected an argument after ','." "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi
printf 'function one value\nreturn $value\nend_function\nresult = one()\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected an incorrect function argument count to fail" >&2
    exit 1
fi
if ! grep -F 'expects 1 argument(s), got 0.' "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi
awk 'BEGIN {
    printf "function many"
    for (i = 0; i < 253; i++) printf " p%d", i
    printf "\nreturn $p252\nend_function\nout (many("
    for (i = 0; i < 253; i++) printf "%s%d", i ? "," : "", i
    printf "))\n"
}' > "$work/program.vk"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "252" ]; then
    printf 'Unexpected maximum-arity function result: %s\n' "$actual" >&2
    exit 1
fi
awk 'BEGIN {
    printf "answer = many("
    for (i = 0; i < 254; i++) printf "%s0", i ? "," : ""
    printf ")\n"
}' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected an oversized function call to fail" >&2
    exit 1
fi
if ! grep -F 'function call has too many arguments.' "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
a, b = 1, 2
a, b = b, a
first, second = "x,y", (a + b * 2)
out $a
out $b
out $first
out $second
EOF
expected="$(printf '2\n1\nx,y\n4')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected multiple assignment output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled multiple assignment output:\n%s\n' "$actual" >&2
    exit 1
fi
printf 'a, b = 1\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected mismatched multiple assignment to fail" >&2
    exit 1
fi
if ! grep -F 'multiple assignment needs the same number of names and values.' "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi
printf 'a, b = 1, 2, 3\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected excess multiple assignment values to fail" >&2
    exit 1
fi
if ! grep -F 'multiple assignment needs the same number of names and values.' "$work/error" >/dev/null; then
    cat "$work/error" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
set saved 1
function fails
    scope
    list items
    list_get item $items 0
    end_scope
end_function
try:
    scope
    set saved 2
    call result fails
    end_scope
catch problem:
    out "caught collection"
    out $saved
try:
    scope
    set saved 3
    throw "failure"
    end_scope
catch problem:
    out $problem
    out $saved
try:
    out (1 / 0)
catch problem:
    out $problem
try:
    value = "text"
    value += 1
catch problem:
    out $problem
EOF
expected="$(printf 'caught collection\n1\nfailure\n1\nDivision by zero.\nNumeric operation requires numbers.')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected cross-scope error handling output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
function bad_clamp:
    scope
    set number 5
    clamp number 10 0
    end_scope
try:
    call unused bad_clamp
catch problem:
    out $problem
try:
    set number 5
    clamp number 0 "bad"
catch problem:
    out $problem
try:
    set number 5
    clamp number 0 $missing
catch problem:
    out $problem
try:
    format result "Hello {missing}"
catch problem:
    out $problem
try:
    format result 1
catch problem:
    out $problem
try:
    set result $missing
catch problem:
    out $problem
try:
    add missing 1
catch problem:
    out $problem
function identity(value):
    return $value
function bad_return():
    return $missing
try:
    call result identity $missing
catch problem:
    out $problem
try:
    call result bad_return
catch problem:
    out $problem
try:
    out $missing
catch problem:
    out $problem
try:
    throw $missing
catch problem:
    out $problem
EOF
expected="$(printf 'clamp requires minimum not greater than maximum.\nNumeric operation requires numbers.\nUnknown variable $missing.\nUnknown variable $missing.\nformat template must be text.\nUnknown variable $missing.\nUnknown variable $missing.\nUnknown variable $missing.\nUnknown variable $missing.\nUnknown variable $missing.\nUnknown variable $missing.')"
for program in "$work/program.vk" "$work/program.vkb"; do
    if [ "$program" = "$work/program.vkb" ]; then "$runner" compile "$work/program.vk" "$program"; fi
    actual="$("$runner" run "$program")"
    if [ "$actual" != "$expected" ]; then
        printf 'Unexpected recoverable error output:\n%s\n' "$actual" >&2
        exit 1
    fi
done

cat > "$work/program.vk" <<'EOF'
total = 0
for i in range(0, 4):
    if i == 0:
        continue
    elif i == 3:
        break
    else:
        total += i
out $total
while total < 5:
    total += 1
out $total
try:
    throw "raised"
catch error:
    out $error
out "after"
function choose value
    if value > 0:
        return 17
    return 0
end_function
call chosen choose 1
out $chosen
if 1:
    out "first"
if 1:
    out "last"
EOF
expected="$(printf '3\n5\nraised\nafter\n17\nfirst\nlast')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected indentation syntax output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled indentation output:\n%s\n' "$actual" >&2
    exit 1
fi

printf 'if 1:\nout "flat"\nend_if\nif 1:\n    # comment\n\tout "tab"\nout "done"\n' > "$work/program.vk"
expected="$(printf 'flat\ntab\ndone')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected mixed indentation output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
out hello
out 0x10
out 1+2
set name 42
out $name
out (name + 1)
function greet
return world
end_function
call result greet
out $result
if 0:
    out "wrong"
else:
    out "else"
end_if
try:
    list items
    list_get value $items 0
catch error:
    out "caught"
end_try
EOF
expected="$(printf 'hello\n0x10\n1+2\n42\n43\nworld\nelse\ncaught')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected legacy or block syntax output:\n%s\n' "$actual" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
step = 2
for i in range(0, 5, step):
    out $i
end_for
step = -2
for i in range(5, 0, step):
    out $i
end_for
for i in range(4, 0, 0 - 2):
    out $i
end_for
i = 3
for i in range(0, i):
    out $i
end_for
i = -2
for i in range(3, 0, i):
    out $i
end_for
try:
    zero = 0
    for i in range(0, 5, zero):
        out "wrong"
    end_for
catch problem:
    out $problem
end_try
try:
    throw "user error"
catch problem:
    out $problem
end_try
function early
    try:
        return 7
    catch problem:
        return 8
    end_try
end_function
try:
    call returned early
    throw "outer error"
catch problem:
    out $returned
    out $problem
end_try
function fails
    throw "inner error"
end_function
function nested
    scope
    call unused fails
    end_scope
end_function
try:
    call unused nested
catch problem:
    out $problem
end_try
try:
    for i in range(0, 4):
        try:
            try:
                if i == 0:
                    continue
                end_if
                if i == 2:
                    break
                end_if
                out $i
            catch inner:
                out "unexpected inner catch"
            end_try
        catch outer:
            out "unexpected outer catch"
        end_try
    end_for
    throw "handler preserved"
catch problem:
    out $problem
end_try
for i in range(0, 3):
    try:
        try:
            throw "stop"
        catch inner:
            break
        end_try
    catch outer:
        out "unexpected catch"
    end_try
end_for
out $i
out (0 and (1 / 0))
out (1 or (1 / 0))
out (2 and 3)
out (0 or 4)
out (1 or 0 and (1 / 0))
out (0 and "not a number")
EOF
expected="$(printf '0\n2\n4\n5\n3\n1\n4\n2\n0\n1\n2\n3\n1\nrange step must not be zero.\nuser error\n7\nouter error\ninner error\n1\nhandler preserved\n0\n0\n1\n1\n1\n1\n0')"
actual="$("$runner" run "$work/program.vk")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected range or throw output:\n%s\n' "$actual" >&2
    exit 1
fi
"$runner" compile "$work/program.vk" "$work/program.vkb"
actual="$("$runner" run "$work/program.vkb")"
if [ "$actual" != "$expected" ]; then
    printf 'Unexpected compiled range or throw output:\n%s\n' "$actual" >&2
    exit 1
fi

printf 'for i in range(0, 1, 0)\nend_for\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected a zero range step to fail" >&2
    exit 1
fi
if ! grep -F 'range step must not be zero.' "$work/error" >/dev/null; then
    echo "Unexpected error for a zero range step:" >&2
    cat "$work/error" >&2
    exit 1
fi

cat > "$work/program.vk" <<'EOF'
leave inside
try caught error
label inside
end_try
label caught
EOF
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected a jump into a try block to fail" >&2
    exit 1
fi
if ! grep -F 'Control-flow target crosses a scope boundary or try block.' "$work/error" >/dev/null; then
    echo "Unexpected error for a jump into a try block:" >&2
    cat "$work/error" >&2
    exit 1
fi

printf 'out (1 and (1 / 0))\n' > "$work/program.vk"
if "$runner" run "$work/program.vk" 2>"$work/error"; then
    echo "Expected the required right-hand operand to be evaluated" >&2
    exit 1
fi
if ! grep -F 'Division by zero.' "$work/error" >/dev/null; then
    echo "Unexpected error while evaluating a logical operand:" >&2
    cat "$work/error" >&2
    exit 1
fi

printf '# first line\nfor\n' > "$work/program.vk"
if "$runner" check "$work/program.vk" 2>"$work/error"; then
    echo "Expected an incomplete for statement to fail" >&2
    exit 1
fi
if ! grep -F "$work/program.vk:2: for needs a loop variable name." "$work/error" >/dev/null; then
    echo "Unexpected error for an incomplete for statement:" >&2
    cat "$work/error" >&2
    exit 1
fi

printf 'try:\n    out "unsafe"\nout "after"\n' > "$work/program.vk"
if "$runner" check "$work/program.vk" 2>"$work/error"; then
    echo "Expected a try block without catch to fail" >&2
    exit 1
fi
if ! grep -F 'try needs a catch.' "$work/error" >/dev/null; then
    echo "Unexpected error for a try block without catch:" >&2
    cat "$work/error" >&2
    exit 1
fi

printf 'if 1:\n    out "ok"\nunknown_instruction\n' > "$work/program.vk"
if "$runner" check "$work/program.vk" 2>"$work/error"; then
    echo "Expected an invalid instruction after an indented block to fail" >&2
    exit 1
fi
if ! grep -F "$work/program.vk:3:" "$work/error" >/dev/null; then
    echo "Unexpected source location after an indented block:" >&2
    cat "$work/error" >&2
    exit 1
fi

echo "Structured syntax tests passed"
