set pagination off
set confirm off
target extended-remote 127.0.0.1:3333
set $n = 0

# 失败路径
break log_failure_throttled
commands
silent
set $n = $n + 1
printf "\n=== FAIL %d ===\n", $n
print message
if raw != 0
  x/6xb raw
end
if $n >= 2
  detach
  quit
end
continue
end

# 成功路径（只在解析通过时命中）
break aht10.c:110
commands
silent
set $n = $n + 1
printf "\n=== OK %d ===\n", $n
print temperature
print humidity
if $n >= 2
  detach
  quit
end
continue
end

printf ">>> breakpoints armed, continue\n"
continue
