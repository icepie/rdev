# Pulse 三平台数据采集逆向

对象：[pulse.egoist.dev](https://pulse.egoist.dev/) v0.1.31（2026-11-19 构建，`vcs.revision 4523581`）。
目标：弄清 Mac / Windows / Linux 三份二进制各自用什么系统接口采集 CPU、内存、磁盘、网络、GPU、电池、温度、进程等数据，并在必要处给出可直接复用的伪代码。

> 本文基于二进制反汇编与运行时类型元数据，不是官方文档。标注 **[确认]** 的条目有反汇编/常量/字符串直接证据；标注 **[推断]** 的条目是按字段与语义还原，未逐指令验证。

## 0. 结论速览

| 数据 | macOS | Windows | Linux |
| --- | --- | --- | --- |
| CPU 总量/分核 | `host_processor_info(PROCESSOR_CPU_LOAD_INFO)` | `NtQuerySystemInformation(SystemProcessorPerformanceInformation)` | `/proc/stat` |
| 内存构成 | `host_statistics64` + `sysctl vm.swapusage` + `kern.memorystatus_*` | `MEMORYSTATUSEX` + `PERFORMANCE_INFORMATION` + `Memory Compression` 进程 | `/proc/meminfo` + `/proc/vmstat` + `/proc/pressure/memory` |
| 磁盘 IO | IOKit `IOBlockStorageDriver/Statistics` | `DeviceIoControl(IOCTL_DISK_PERFORMANCE)` on `\\.\PhysicalDriveN` | `/proc/diskstats` |
| 卷 | `getfsstat` | `GetLogicalDrives`/`GetVolumeInformation`/`GetDiskFreeSpaceEx` | `/proc/mounts` + `statfs` |
| 网络接口 | `sysctl NET_RT_IFLIST2` + SystemConfiguration | `GetIfTable2Ex`/`GetIfEntry2` | `/proc/net/dev` + `/sys/class/net/*` |
| 连接 | `net.inet.tcp/udp.pcblist_n` + `nettop` | `GetExtendedTcpTable`/`GetExtendedUdpTable` | `/proc/net/{tcp,tcp6,udp,udp6}` + fd 反查 PID |
| GPU 利用率 | IOKit `IOAccelerator/PerformanceStatistics` + IOReport | PDH `\GPU Engine(*)\Utilization Percentage` | `/sys/class/drm` + `fdinfo` + NVML |
| GPU 每进程 | `IOUserClientCreator` + `accumulatedGPUTime` | PDH 实例名 `pid_…_engtype_…` | `drm-engine-*` fdinfo + NVML 进程采样 |
| GPU 温度 | SMC；部分机型 IOHID | PDH `\Thermal Zone Information(*)\High Precision Temperature` | hwmon / `thermal_zone` / NVML |
| 电池 | IOKit `AppleSmartBattery` + IOPS | **仅** `GetSystemPowerStatus` | `/sys/class/power_supply/BAT*` |
| 整机功率 | `PowerTelemetryData.SystemLoad`（缺失用 `SystemPowerIn`，mW→W） | 无 | RAPL `energy_uj` |
| 进程 | `kern.proc.all` + `ps` + `proc_pid_rusage` | `NtQuerySystemInformation(SystemProcessInformation)` + Token | `/proc/*` |
| 图标 | `NSWorkspace iconForFile:` | `SHGetFileInfoW` | XDG `.desktop` + 图标主题 |
| 阻止睡眠 | `IOPMCopyAssertionsByProcess` | 无 | `/run/systemd/inhibit/*` |

一句话：**macOS 最全（Mach + IOKit + ObjC + 私有 SPI），Linux 全靠 `/proc`、`/sys` 和 NVML，Windows 是 PDH + NT 原生 API 的组合，电池只有百分比。**

### 0.1 容易踩的坑

| 坑 | 事实 |
| --- | --- |
| CPU/GPU 百分比 | 三平台都输出 0..1 的**比例**，不是 0..100；显示时才乘 100 |
| macOS 的 Free | 不是 `free_count`，而是 `Total - Used`（Used = App+Wired+Compressed） |
| Linux 的 Free/Used | Free = `MemFree`；Used = `Total - MemAvailable`，两者不互补 |
| Windows 的 Swap | `CommitLimit/CommitTotal` 超出物理内存的部分，不是页面文件使用量 |
| Windows 的 Compressed | 取自名为 `Memory Compression` 的进程工作集，不是 PDH 计数器 |
| 电池剩余时间 | 统一存**纳秒**；macOS 原始值是分钟，Windows 原始值是秒 |
| Windows GPU | PDH 实例值先 /100 再 clamp 0..1，实例名里带 pid/luid/engtype |
| 首帧 | 只建基线，不产出速率；首帧间隔被压到 250ms |

## 1. 逆向方法与证据

- 发布物：GitHub `egoist/pulse-feedback` v0.1.31。
- 三份二进制：

| 平台 | 文件 | 大小 | 符号 |
| --- | --- | --- | --- |
| macOS arm64 | `Pulse.app/Contents/MacOS/Pulse` | 16.3 MB | symtab 仅 18708 项（含 pclntab 恢复） |
| Windows amd64 | `Pulse.exe` | 17.8 MB | 完全剥离 |
| Linux amd64 | `pulse` | 17.1 MB | 完全剥离 |

- 构建信息（`go version -m`）：Go 1.27.1、`CGO_ENABLED=0`、`-trimpath`、模块 `pulse`；依赖只有 `mygo`（UI，GPU 绘制）、`purego`（dlopen/dlsym）、`x/sys`、`go-text/typesetting`。**没有** gopsutil/sysinfo 之类库，全部采集代码自写。
- 虽然 Linux/Windows 符号表被剥，`.gopclntab` 仍含全部函数名和源文件名；用 `debug/gosym` 解析即可恢复：

```go
f, _ := elf.Open(path)                                  // 或 pe.Open / macho.Open
pcln, _ := f.Section(".gopclntab").Data()               // PE 需扫描 .rdata 的 magic
tab, _ := gosym.NewTable(nil, gosym.NewLineTable(pcln, text.Addr))
for _, fn := range tab.Funcs { /* fn.Name, fn.Entry, fn.End */ }
```

- 类型元数据保留完整结构体字段名（`metrics.Battery`、`metrics.GPU`、`metrics.Snapshot`…），字段顺序即内存布局，可与反汇编偏移一一对应。
- 常量级证据：
  - macOS `host_processor_info` 的 flavor = **2**（`PROCESSOR_CPU_LOAD_INFO`）。
  - Windows `NtQuerySystemInformation` 的 class = **8**（分核 CPU）、**5**（进程表）。
  - Windows 磁盘 `IOCTL_DISK_PERFORMANCE` = **0x70020**，输出 88 字节 `DISK_PERFORMANCE`。
  - Linux 内存压力阈值 **0.1 / 0.4**，健康度阈值 **0.8**。
  - 采样器首帧间隔上限 **250 ms**（`0xEE6B280` ns）。
- 采集代码集中在 `pulse/internal/metrics`，按平台分文件：`linux.go / linux_gpu.go / darwin*.go / windows*.go`。

## 2. 数据模型与单位

```go
type Snapshot struct {
    Time time.Time; Interval int64
    CPU CPU; Memory Memory; Disk DiskIO; Volumes []Volume
    Network Network; GPUs []GPU; Battery *Battery
    Power float64; Thermal int; Temperatures []Temperature
    Awake []Assertion; Load [3]float64; Uptime int64; Threads int
    Processes []Process; Connections []Connection; Restricted int
}

type CPU struct { Usage, User, System, Idle float64; Cores []Core }
type Core struct { Usage, User, System float64 }

type Memory struct {
    Total, Used, App, Wired, Compressed, Cached, Free uint64
    SwapTotal, SwapUsed uint64
    Pressure float64; PressureLevel int
    PageIns, PageOuts float64
}

type Battery struct {
    Percent float64; Charging, OnAC, Full bool
    TimeToEmpty, TimeToFull int64          // 纳秒
    Cycles, DesignCapacity, FullCapacity, Capacity int
    Health, Temperature, Voltage, Amperage, Power float64
    AdapterWatts int; AdapterName, Condition string
}
```

单位（三平台一致，除特别说明）：

| 字段 | 单位 |
| --- | --- |
| CPU `Usage/User/System/Idle`、`Core.*` | 0..1 的**比例**（UI 再 ×100） |
| `Memory.*`、`Disk.*Total*`、`Process.Memory` | 字节 |
| `Memory.Pressure` | 0..1（Linux=PSI 占用，mac=1-剩余%，Windows=load%） |
| `Memory.PressureLevel` | 0/1/2；阈值 Linux 0.1/0.4、mac raw 2/4、Windows 85%/95% |
| `DiskIO.*Rate`、`Process.DiskRead/Write` | 字节/秒 |
| `Network.*Rate`、`Process.NetRx/Tx` | 字节/秒；`*Total` 字节 |
| `GPU.Usage/Renderer/Tiler`、`GPUEngine.Usage`、`Process.CPU/GPU` | 0..1 |
| `Battery.Percent` | 0..100 |
| `Battery.Health` | 0..1（UI ×100） |
| `Battery.TimeToEmpty/TimeToFull`、`Process.CPUTime` | 纳秒 |
| `Battery.Power`、`Snapshot.Power`、`Process.Power` | 瓦（放电为负） |
| `Process.Wakeups` | 次/秒 |
| `Temperature.Celsius`、`Battery.Temperature` | °C |

采样时序（`(*Sampler).Start.func1`，反汇编确认）：

```text
ticker interval = 用户/配置间隔
第一帧：interval = min(interval, 250ms)      // 快速出首屏
之后：每帧记录真实 elapsed，作为所有速率的分母
System() 只取一次并缓存（hostname/OS/型号/核数/内存…）
端口/连接按需采样（SetPorts/SetConnections 打开后才做）
```

缓存与代际（Linux 结构体可证，mac/Windows 同思路）：

```text
names map[procKey]procName{name, path, bundle, icon, helper, user, app, young, seen}
procs map[procKey]procPrev{cpu, read, write, energy, wakeups, seen}

procKey = {pid, starttime}       # 防 PID 复用
每帧：命中则复用名称/图标/用户；未见到的条目按 seen 老化淘汰
名称/图标解析昂贵（exe、.desktop、NSRunningApplication），不是每帧全量重算
```

`Restricted`：读不到详细信息（权限/受保护进程）的计数；单进程另有 `Restricted bool`。

## 3. Linux

### 3.1 CPU / 负载 **[确认]**

```text
/proc/stat 每行 "cpu" 或 "cpuN"：
  user nice system idle iowait irq softirq steal [guest guest_nice]

user   = user + nice
system = system + irq + softirq
idle   = idle + iowait
total  = 上述 8 项之和
Δ 后（首帧只建基线）：
  Usage  = 1 - Δidle/Δtotal
  User   = Δuser/Δtotal
  System = Δsystem/Δtotal
  Core 同公式，逐核输出
```

- 负载：`/proc/loadavg` 前三个 float；运行时长：`/proc/uptime`。
- CPU 型号：`/proc/cpuinfo` 的 `model name`；无 cpufreq 读取（二进制中没有 `cpufreq` 字符串）。

### 3.2 内存 **[确认字段，组合已按指令核对]**

来源：

```
/proc/meminfo            MemTotal MemFree MemAvailable Buffers Cached
                         SReclaimable Shmem Zswap SwapTotal SwapFree
                         Unevictable KernelStack PageTables SUnreclaim
/proc/vmstat             pgmajfault pswpout (pswpin 读取但未使用)
/proc/pressure/memory    some avg10
```

计算（与 `sampleMemory` 的 `divsd/sub/cmov` 指令一一对应）：

```text
Total      = MemTotal
Free       = MemFree
Used       = Total - min(MemAvailable, Total)
             # MemAvailable 为 0 的老内核回退：Total - (Buffers + Cached)
Cached     = Buffers + Cached + SReclaimable - min(Shmem, 上式)
Cached     = min(Cached, Total)
Wired      = Unevictable + KernelStack + PageTables + SUnreclaim
Wired      = min(Wired, Used)
Compressed = Zswap
App        = Used - min(Wired + Compressed, Used)
SwapUsed   = SwapTotal - min(SwapTotal, SwapFree)

Pressure   = min(PSI("some avg10") / 100, 1.0)
             读不到 PSI 时回退：Used / Total
PressureLevel:
  0                  Pressure < 0.1
  1                  0.1 <= Pressure < 0.4
  2                  Pressure >= 0.4
PageIns    = Δpgmajfault / Δt        # 注意：是 major fault 速率，不是 page-in 字节
PageOuts   = Δpswpout / Δt
```

### 3.3 磁盘与卷 **[确认]**

```text
# IO：/proc/diskstats
字段：reads_completed reads_merged sectors_read ms_read
      writes_completed writes_merged sectors_written ...
过滤：仅保留 /sys/block/<dev> 存在的整盘（分区/loop 不重复计）
bytes  = sectors << 9          # ×512
ReadRate  = Δsectors_read*512/Δt    WriteRate = Δsectors_written*512/Δt
ReadOps   = Δreads/Δt               WriteOps  = Δwrites/Δt

# 卷：/proc/mounts（unescape \040 \011 \012 \134）+ statfs
Total = f_blocks * f_frsize
Free  = f_bavail * f_frsize
Used  = Total - Free
Root  = (mount == "/")；ReadOnly = MNT_RDONLY；Removable 依设备路径判断
```

### 3.4 网络 **[确认]**

```text
/proc/net/dev 每接口：rx bytes packets，tx bytes packets
/sys/class/net/<if>/type|wireless|speed|operstate|address
分类依据（字符串常量直接可见）：
  lo → Loopback；eth* → Ethernet；wl* / wireless → Wi-Fi
  wwan* → Cellular；tun/tap/wg/ppp/vpn → VPN（显示 "VPN %d"）
  veth/docker/br-/virbr/flannel/cni → 虚拟网桥（Bridge/Other）
rate = Δbytes / Δt；Speed 来自 /sys/class/net/<if>/speed
```

### 3.5 GPU **[确认]**

三条来源合并进 `GPU`：

```text
(a) 枚举与 sysfs（AMD/Intel）
  /sys/class/drm/card[0-9]*/
  device/{vendor,device,product_name}
  gpu_busy_percent
  mem_info_vram_used
  mem_info_vram_total
  hwmon/hwmon*/temp*_input
  名称：0x10de=NVIDIA、0x1002=AMD、0x8086=Intel；
       再查 pci.ids（/usr/share/hwdata/pci.ids、/usr/share/misc/pci.ids、
       /usr/share/pci.ids）补市场名

(b) NVML（NVIDIA）
  dlopen("libnvidia-ml.so.1")
  nvmlInit_v2
  nvmlDeviceGetCount_v2
  nvmlDeviceGetHandleByIndex_v2
  nvmlDeviceGetName
  nvmlDeviceGetMemoryInfo          {total, free, used}
  nvmlDeviceGetTemperature
  nvmlDeviceGetUtilizationRates    {gpu, memory}
  nvmlDeviceGetEncoderUtilization
  nvmlDeviceGetDecoderUtilization
  nvmlDeviceGetProcessUtilization  {pid, sm, mem, enc, dec, timestamp}

(c) DRM fdinfo（每进程）
  /proc/<pid>/fd/* → readlink → /dev/dri/cardN
  /proc/<pid>/fdinfo/<fd>：
    drm-engine-<engine>: <ns>
    drm-engine-capacity-<engine>: <n>
    drm-total-cycles-<engine>: <cycles>
    drm-cycles-<engine>: <cycles>
    drm-resident-<region>: <bytes>
    drm-memory-<region>: <bytes>

  busy = Δns / Δt；没有 ns 时用 Δcycles / Δtotal-cycles        [推断]
  同一 pdev/引擎按 busy 归一后分摊到客户端（drmShares）        [推断]
  engine 名：3D / Compute / Copy / Video Decode / Video Encode / Video Processing
```

内部结构（反射元数据）：

```go
drmBusy{ns, cycles, total, capacity uint64}
drmKey {pdev, client, engine string}
drmCard{dev, pdev, vendor, name string}
nvmlUtilization{gpu, memory uint32}
nvmlProcSample{pid, timeStamp uint64; sm, mem, encode, decode uint32}
```

### 3.6 电池与功率 **[确认]**

```text
glob /sys/class/power_supply/BAT*
字段：capacity status cycle_count
      energy_now energy_full energy_full_design
      charge_now charge_full charge_full_design
      current_now voltage_now power_now type online

Percent   = capacity                                   # 0..100
Charging  = status == "Charging"
Full      = status == "Full"
OnAC      = 任一 /sys/class/power_supply/*/type == "Mains"
            且 online == 1
Cycles    = cycle_count
Voltage   = voltage_now / 1e6                          # V

# 容量统一折算为 mAh 整数：
if energy_full > 0 && Voltage > 0:
    FullCapacity   = energy_full        / Voltage / 1000
    DesignCapacity = energy_full_design / Voltage / 1000
    Capacity       = energy_now         / Voltage / 1000
else:
    FullCapacity   = charge_full        / 1000
    DesignCapacity = charge_full_design / 1000
    Capacity       = charge_now         / 1000

Health    = min(FullCapacity / DesignCapacity, 1.0)     # 0..1
Power     = power_now / 1e6                             # W
            否则 current_now / 1e6 * Voltage            # W
if !Charging: Power = -Power                            # 放电为负

# 剩余时间（仅放电且 Power<0 时计算），单位纳秒：
hours = Capacity/1000 * Voltage / (-Power)              # Ah*V/W
TimeToEmpty = hours * 3.6e12                            # ns
TimeToFull  = 0

Condition = Health < 0.8 ? "Service Recommended" : "Normal"

# 整机功率：Intel RAPL
/sys/class/powercap/intel-rapl:0/energy_uj
Power = ΔµJ / Δt / 1e6                                  # W
```

Linux 不填 `Amperage`、`Temperature`、`AdapterWatts`、`AdapterName`、`Full` 之外的适配器信息（反汇编中无对应读取）。

### 3.7 温度 **[确认]**

```text
/sys/class/hwmon/hwmon*/name
/sys/class/hwmon/hwmon*/temp*_input        # millidegree
/sys/class/thermal/thermal_zone*/type
/sys/class/thermal/thermal_zone*/temp
按 hwmon name / zone type 归组：Processor / GPU / Storage / Battery / System
每组取最大值作为 Max；Celsius = value / 1000
```

### 3.8 进程 / 端口 / 唤醒 **[确认]**

```text
for pid in /proc:
  /proc/<pid>/stat      state ppid utime stime nice num_threads starttime rss
  /proc/<pid>/status    Uid
  /proc/<pid>/cmdline   NUL 分割；joinArgs 按 shell 规则加引号
  /proc/<pid>/exe       readlink → 真实路径
  /proc/<pid>/io        read_bytes write_bytes
  /etc/passwd           uid → name

CPU     = Δ(utime + stime) / CLK_TCK / Δt
Memory  = rss * pagesize
Threads = num_threads
DiskRead/Write = Δread_bytes/write_bytes per s
State   = R/S/D/Z/T 映射为 Running/Sleeping/…/Zombie
App/Icon = XDG .desktop 索引（见 3.9）

# 连接（按需）
/proc/net/{tcp,tcp6,udp,udp6}
  每行：local hex:port remote hex:port state ... inode
  walk /proc/*/fd → socket:[inode] 建立 inode→PID
  TCP state 映射 Closed/Connecting/Connected/Closing

# 阻止睡眠
/run/systemd/inhibit/* 读取 WHAT/WHO/WHY/MODE/PID，排除自身
```

### 3.9 系统信息与图标 **[确认]**

```text
/etc/os-release        NAME VERSION_ID PRETTY_NAME
unix.Uname             kernel / arch
/proc/cpuinfo          model name
/sys/class/dmi/id/     product_name / sys_vendor
hostname()
图标：$XDG_DATA_HOME + $XDG_DATA_DIRS 下
      applications/*.desktop（Exec、Icon）
      icons/{hicolor,Adwaita,Papirus,breeze,Yaru,elementary}/…
      Icon 可为绝对路径，或主题内 png/svg 文件名
```

## 4. macOS

### 4.1 CPU **[确认]**

```text
host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO /*2*/,
                    &count, &info, &infoCount)
每核 4 × uint32：USER SYSTEM IDLE NICE
Δ 后：
  Usage = 1 - Δidle/Δtotal
  User  = Δuser/Δtotal
  System= Δsystem/Δtotal
  total = user+system+idle+nice
最后 vm_deallocate(task, info, infoCount*4)

核心类型：
  IORegistry "IODeviceTree:/cpus" 下按 logical-cpu-id 找节点，
  读 "cluster-type"（P/E 标记）
  sysctl hw.nperflevels / hw.perflevel{0,1}.physicalcpu
         hw.perflevel{0,1}.name / hw.physicalcpu / hw.logicalcpu
  → CoreKinds []uint8、PerfCores/EffCores、PerfName/EffName
```

### 4.2 内存 **[确认]**

```text
sysctl hw.memsize                      → Total
sysctl hw.pagesize                     → pageSize
host_statistics64(HOST_VM_INFO64 /*4*/) → vm_statistics64 页计数
  internal_page_count        (0x8c)
  purgeable_count            (0x58)
  wire_count                 (0x0c)
  compressor_page_count      (0x80)
  external_page_count        (0x88)
  pageins                    (0x20, uint64)
  swapouts                   (0x78, uint64)

计算（pageSize 统一乘，逐指令核对）：
  App        = (internal_page_count - min(purgeable, internal)) * pageSize
  Wired      = wire_count * pageSize
  Compressed = compressor_page_count * pageSize
  Cached     = (external_page_count + purgeable_count) * pageSize
  Used       = min(App + Wired + Compressed, Total)
  Free       = Total - Used
  PageIns    = Δpageins  / Δt
  PageOuts   = Δswapouts / Δt

sysctl vm.swapusage (xsw_usage)
  xsu_total → SwapTotal ; xsu_used → SwapUsed

sysctl kern.memorystatus_vm_pressure_level
  原始值 1/2/4（normal/warning/critical）→ PressureLevel 0/1/2
sysctl kern.memorystatus_level            # 0..100，剩余内存百分比
  Pressure = clamp(1 - level/100, 0, 1)   # 已用压力，0..1
```

### 4.3 磁盘与卷 **[确认]**

```text
IOServiceMatching("IOBlockStorageDriver")
  → IORegistryEntryCreateCFProperties
  → "Statistics" 字典：
      "Bytes (Read)"        "Bytes (Write)"
      "Operations (Read)"   "Operations (Write)"
  → Δ/Δt 得速率
  另读 "Physical Interconnect"、"Physical Interconnect Location"、
      "Protocol Characteristics" 用于展示

卷：getfsstat()
  f_mntonname / f_mntfromname / f_fstypename / statfs
  显示名：ObjC NSFileManager displayNameAtPath:
```

### 4.4 网络与连接 **[确认]**

```text
# 接口
sysctl NET_RT_IFLIST2 → if_msghdr2 + if_data64
  ibytes / obytes / ipackets / opackets / baudrate
SystemConfiguration:
  SCNetworkInterfaceCopyAll
  SCNetworkInterfaceGetBSDName / GetLocalizedDisplayName / GetInterfaceType
  → Wi-Fi / Ethernet / Thunderbolt / VPN / Loopback / Cellular
  VPN 显示 "VPN %d"

# 连接
sysctl net.inet.tcp.pcblist_n / net.inet.udp.pcblist_n
  → 五元组、state、pid

# 每连接流量与 RTT：nettop
PTY 中启动：
  /usr/bin/nettop -L 0 -s <interval> -x -n \
      -J interface,state,bytes_in,bytes_out,rtt_avg
解析表头与每行：
  local<->remote  state  bytes_in  bytes_out  rtt
  rtt 单位按后缀 ns/us/ms/s 归一
pcblist 提供 PID/端口归属，nettop 提供字节与 RTT
```

### 4.5 GPU **[确认]**

```text
(a) 总体
IOServiceMatching("IOAccelerator")
  → "PerformanceStatistics" 字典：
      "Device Utilization %"
      "Renderer Utilization %"
      "Tiler Utilization %"
      "In use system memory"
      "Alloc system memory"
      "vramUsedBytes"
      "model"
      "gpu-core-count"
  → Usage / Renderer / Tiler / MemoryUsed / MemoryTotal / Name / Cores

(b) 每进程
  同一 IOAccelerator 服务的 "IOUserClientCreator"（形如 "pid 1234, ..."）
  + "accumulatedGPUTime" 增量
  → 按 PID 汇总，Δt 归一为 0..1

(c) 频率/档位
  dlopen("/usr/lib/libIOReport.dylib")
    IOReportCopyChannelsInGroup("GPU Stats")
    IOReportCreateSubscription
    IOReportCreateSamples
    IOReportCreateSamplesDelta
    IOReportStateGetCount
    IOReportStateGetNameForIndex
    IOReportStateGetResidency
    通道组："GPU Performance States"
  频率表：IORegistry "IODeviceTree:/arm-io/pmgr" 属性 "voltage-states9"
          二进制数组，parseVoltageStates 解码为 {频率, 电压}

(d) 温度
  SMC（见 4.7）；部分机型 IOHID 传感器
```

### 4.6 电池与功率 **[确认]**

```text
IOServiceMatching("AppleSmartBattery") → CFProperties 字典

Percent        = min(100, CurrentCapacity / MaxCapacity * 100)
Cycles         = CycleCount
DesignCapacity = DesignCapacity（缺失时回退其余容量键）
FullCapacity   = 依次尝试 AppleRawMaxCapacity / NominalChargeCapacity /
                 FullChargeCapacity / MaxCapacity，取第一个 >0
Capacity       = 依次尝试 AppleRawCurrentCapacity / RemainingCapacity /
                 CurrentCapacity，取第一个 >0
Voltage        = Voltage / 1000              # mV → V
Amperage       = Amperage / 1000             # mA → A
Temperature    = Temperature / 100           # 0.01°C → °C
Power          = Voltage * Amperage          # W，放电为负
Health         = min(FullCapacity / DesignCapacity, 1.0)
Charging       = IsCharging
OnAC           = ExternalConnected
Full           = FullyCharged

# 时间：分钟 → 纳秒（×60e9），0/负数/65535 视为未知
TimeToEmpty = AvgTimeToEmpty * 60e9   （仅 !OnAC）
TimeToFull  = AvgTimeToFull  * 60e9   （仅 Charging）

# 适配器
AdapterWatts = AdapterDetails.Watts    （仅在 AC）
AdapterName  = AdapterDetails.Name

# 整机功率：优先电池遥测
Snapshot.Power = (PowerTelemetryData.SystemLoad
                   ?? PowerTelemetryData.SystemPowerIn) / 1000   # mW → W

Condition = Health < 0.8 ? "Service Recommended" : "Normal"
```

### 4.7 温度、散热与唤醒 **[确认]**

```text
SMC：
  IOServiceMatching("AppleSMC") + IOServiceOpen
  IOConnectCallStructMethod（SMCReadKey 的 80 字节 key 结构）
  用于 GPU 温度与部分传感器

HID：
  IOHIDEventSystemClientCreate / SetMatching / CopyServices
  IOHIDServiceClientCopyProperty("Product"/"PrimaryUsagePage"/"PrimaryUsage")
  IOHIDServiceClientCopyEvent + IOHIDEventGetFloatValue
  按 appleSensorKind 归组：Processor / GPU / Storage / Battery / System

散热压力：NSProcessInfo.thermalState
  Nominal / Fair / Serious / Critical

唤醒持有：
  IOPMCopyAssertionsByProcess → 每 PID 的
  AssertName / AssertType / AssertLevel
  Display 标记用于“保持屏幕/系统唤醒”
```

### 4.8 进程 **[确认 + 少量推断]**

```text
sysctl kern.proc.all (KERN_PROC_ALL) → kinfo_proc[]
  缓冲区不足时倍增重试（"kern.proc.all: the table kept growing"）
  取 pid/ppid/uid/state/nice/starttime/comm

名称与 App 归属：
  可执行路径向上找 Foo.app/Contents/MacOS
  NSRunningApplication / _LSCopyApplicationInformation（私有 SPI）
  responsibleApp：responsibility_get_pid_responsible_for_pid
  Helper 判定：.xpc、嵌套 .app、Electron 辅助进程
  显示名：lsDisplayName / CFBundleDisplayName

CPU / 内存：
  /bin/ps -axo pid=,rss=,time=
      rss= KB → bytes；time= 累计 CPU 时间（parsePSTime）
  proc_pidinfo(PROC_PIDTASKINFO) → 线程数等
  proc_pid_rusage(RUSAGE_INFO_V6)：
      ri_user_time / ri_system_time
      ri_phys_footprint / ri_resident_size
      ri_diskio_bytesread / ri_diskio_byteswritten
      ri_energy_nj / ri_interrupt_wkups 等
  → CPU%、RSS、磁盘、每进程功耗（Δri_energy_nj/Δt）与唤醒
  GPU：4.5(b) 的 accumulatedGPUTime 增量
  端口：pcblist + fd 扫描

注：rusage 版本在 init 时选择（v4/v6），字段按偏移读取；
    "Power 来自 ri_energy_nj" 属推断，未逐偏移验证。
```

### 4.9 系统信息、图标 **[确认]**

```text
sysctl hw.model / machdep.cpu.brand_string / kern.osproductversion /
       kern.osversion / kern.osrelease / hw.machine / hw.memsize
/usr/sbin/system_profiler -json SPHardwareDataType
  → 序列号、机型、芯片、核心数、内存（补充 sysctl）
unix.Uname → Darwin / 内核版本
图标：NSWorkspace iconForFile: / iconForFileType:
      CGImage → PNG（imagePNG）
本机图标：ComputerIcon
```

## 5. Windows

### 5.1 CPU **[确认]**

```text
NtQuerySystemInformation(SystemProcessorPerformanceInformation /*8*/,
                         buf, ncores*48, &ret)
  每核 SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION：
    IdleTime KernelTime UserTime DpcTime InterruptTime InterruptCount
    （6 × 8 = 48 字节，缓冲区大小 = 核数 × 48）

Δ 后：
  total   = ΔKernel + ΔUser          # Kernel 已包含 Idle
  Usage   = 1 - ΔIdle/total
  System  = (ΔKernel - ΔIdle)/total
  User    = ΔUser/total
  均为 0..1

# 整机值由分核累加得到（循环内 addsd 累加）；GetSystemTimes 字符串存在于
# 二进制中，但不在此采样路径上。
```

### 5.2 内存 **[确认]**

```text
GlobalMemoryStatusEx → MEMORYSTATUSEX
  dwMemoryLoad (0x4) / ullTotalPhys (0x8) / ullAvailPhys (0x10)

GetPerformanceInfo → PERFORMANCE_INFORMATION（页数，需 × PageSize）
  CommitTotal (0x8) / CommitLimit (0x10)
  SystemCache (0x30) / KernelNonpaged (0x48)
  PageSize (0x50) / ThreadCount (0x60)

计算（逐指令核对，Snapshot.Memory 偏移 0x58 起）：
  Total      = ullTotalPhys
  Free       = ullAvailPhys
  Used       = Total - Free
  Pressure   = dwMemoryLoad / 100                     # 0..1
  PressureLevel:
      0                         load < 85%
      1                         85% <= load < 95%
      2                         load >= 95%
  Cached     = min(SystemCache * PageSize, Total)
  Wired      = min(KernelNonpaged * PageSize, Used)
  SwapTotal  = max(0, CommitLimit * PageSize - Total)  # commit 超出物理内存的部分
  SwapUsed   = min(max(0, CommitTotal * PageSize - Total), SwapTotal)
  Compressed = min(缓存值, Used - Wired)
               缓存值来自进程枚举：名为 "Memory Compression" 的进程工作集
  App        = Used - Wired - Compressed
  Threads    = ThreadCount（写入 Snapshot.Threads）
```

注意：`Swap*` 是**提交量（commit charge）超出 RAM 的部分**，不等同于页面文件
的已用/总量；`ullTotalPageFile` / `ullAvailPageFile` 虽然被读入，但未用于这两个字段。

### 5.3 磁盘与卷 **[确认]**

```text
# 物理盘 IO
for n in 0..:
  h = CreateFile(`\\.\PhysicalDrive<n>`, GENERIC_READ, share RW)
  DeviceIoControl(h, IOCTL_DISK_PERFORMANCE /*0x70020*/,
                  nil, 0, &perf, 88, &ret)
  DISK_PERFORMANCE：
    BytesRead / BytesWritten / ReadCount / WriteCount
  Δ/Δt → ReadRate/WriteRate/ReadOps/WriteOps

# 卷
GetLogicalDrives / GetLogicalDriveStringsW（MULTI_SZ 解析）
GetDriveTypeW（固定/可移动/网络/光驱）
GetVolumeInformationW（卷标、FS、只读）
GetDiskFreeSpaceExW（Total/Free）
FindFirstVolumeW / FindNextVolumeW + QueryDosDeviceW（无盘符卷）
```

### 5.4 网络与连接 **[确认]**

```text
GetIfTable2Ex(MibIfTableNormal) → MIB_IF_ROW2[]
  Alias / Description / Type / OperStatus
  InOctets / OutOctets / InUcastPkts / OutUcastPkts
  ReceiveLinkSpeed / TransmitLinkSpeed
GetIfEntry2 按 LUID 刷新单接口
GetAdaptersAddresses 补充友好名
WCHAR → string；rate = Δ/Δt

连接：
GetExtendedTcpTable(..., TCP_TABLE_OWNER_PID_ALL)
GetExtendedUdpTable(..., UDP_TABLE_OWNER_PID)
  行含 local/remote addr:port、state、owning PID
PID → 进程名/图标
```

### 5.5 GPU 与温度 **[确认]**

```text
PDH（pdh.dll）：
  PdhOpenQueryW
  PdhAddEnglishCounterW("\GPU Engine(*)\Utilization Percentage")
  PdhAddEnglishCounterW("\GPU Adapter Memory(*)\Dedicated Usage")
  PdhAddEnglishCounterW("\GPU Adapter Memory(*)\Shared Usage")
  PdhCollectQueryData
  PdhGetFormattedCounterArrayW
  PdhCloseQuery

实例名：
  pid_<pid>_luid_0x<high>_0x<low>_phys_0_eng_0_engtype_3D
  → PID、LUID、engtype
值 /100，clamp 0..1；同一 PID + 同一引擎去重合并
engtype → 3D / Compute / Copy / Video Decode / Video Encode / Video Processing
LUID → 适配器；Dedicated + Shared → MemoryUsed
GPU 名称：EnumDisplayDevicesW / 注册表（见 5.8）

温度：
  PDH "\Thermal Zone Information(*)\High Precision Temperature"
  实例名含 CPU/GPU/MEM/BAT/GFX 时映射到对应部件
```

### 5.6 电池 **[确认]**

```text
GetSystemPowerStatus(&SYSTEM_POWER_STATUS)
  ACLineStatus(0) / BatteryFlag(1) / BatteryLifePercent(2)
  BatteryLifeTime(4, 秒) / BatteryFullLifeTime(8, 秒)

无电池/无效：BatteryFlag == 0x80(NoSystemBattery) 或 0xff，
             或 BatteryLifePercent > 100 → 返回 nil

Percent   = BatteryLifePercent                 # 0..100
OnAC      = ACLineStatus == 1
Charging  = BatteryFlag & 8
Full      = OnAC && Percent >= 100
Condition = "Normal"                           # 固定值
TimeToEmpty = BatteryLifeTime * 1e9            # 秒 → 纳秒（仅放电且 != 0xffffffff）
TimeToFull  = 0                                # 未采集
```

Windows 不采集循环次数、设计容量、健康度、电池温度。二进制中没有
`CycleCount`、`DesignedCapacity`、`MSAcpi_*`、`Win32_Battery`、`IOCTL_BATTERY_*`。

### 5.7 进程、图标、用户 **[确认]**

```text
NtQuerySystemInformation(SystemProcessInformation /*5*/)
  SYSTEM_PROCESS_INFORMATION：
    ImageName
    UniqueProcessId / InheritedFromUniqueProcessId
    ThreadCount / CreateTime
    KernelTime / UserTime
    WorkingSetSize / PrivatePageCount
    ReadTransferCount / WriteTransferCount   # 每进程磁盘 IO，按偏移推断
EnumProcesses 兜底
QueryFullProcessImageNameW → 完整路径
NtQueryInformationProcess(ProcessCommandLineInformation /*60*/) → PEB 命令行
OpenProcessToken + GetTokenInformation(TokenUser) + LookupAccountSidW
  → DOMAIN\user
EnumWindows + GetWindowThreadProcessId → 有窗口的进程（App 分组）
图标：SHGetFileInfoW(SHGFI_ICON) → HICON → PNG
```

### 5.8 系统信息 **[确认]**

```text
HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\BIOS
  SystemManufacturer / SystemProductName
HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0
  ProcessorNameString
HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion
  ProductName / DisplayVersion / CurrentBuild
GetComputerNameExW / GetNativeSystemInfo / RtlGetVersion
→ "Windows 11 26H1" / "NT 10.0.26100" 等
```

## 6. 可复用伪代码骨架

```go
func rate(now, prev uint64, dt float64) float64 { return float64(now-prev) / dt }
func ratio(part, total uint64) float64 {
    if total == 0 { return 0 }
    return float64(part) / float64(total)
}

// ---------------- Linux ----------------
func (l *linux) sampleCPU() {
    for line := range readLines("/proc/stat") {
        if !strings.HasPrefix(line, "cpu") { continue }
        f := fields(line)
        cur := cpuTimes{
            user:   f[1] + f[2],
            system: f[3] + f[6] + f[7],
            idle:   f[4] + f[5],
        }
        cur.total = cur.user + cur.system + cur.idle
        prev := l.cpu[i]
        l.cpu[i] = cur
        core.Usage = 1 - ratio(cur.idle-prev.idle, cur.total-prev.total)
        core.User  = ratio(cur.user-prev.user, cur.total-prev.total)
        core.System= ratio(cur.system-prev.system, cur.total-prev.total)
    }
}

func (l *linux) sampleMemory() {
    m  := parseKV("/proc/meminfo")
    vm := parseKV("/proc/vmstat")
    total, avail := m["MemTotal"], m["MemAvailable"]
    used := total - min(avail, total)
    cached := m["Buffers"] + m["Cached"] + m["SReclaimable"]
    cached -= min(m["Shmem"], cached)
    wired := m["Unevictable"] + m["KernelStack"] +
             m["PageTables"] + m["SUnreclaim"]
    wired = min(wired, used)
    compressed := m["Zswap"]
    app := used - min(wired+compressed, used)

    pressure := 0.0
    if psi, err := parsePSI("/proc/pressure/memory"); err == nil {
        pressure = min(psi["some"].avg10/100, 1)
    } else if total > 0 {
        pressure = float64(used) / float64(total)
    }
    // PageIns = Δpgmajfault/Δt, PageOuts = Δpswpout/Δt
}

func (l *linux) readBattery() *Battery {
    dir := firstGlob("/sys/class/power_supply/BAT*")
    if dir == "" { return nil }
    b := &Battery{Percent: float64(readUint(dir, "capacity"))}
    status := readString(dir, "status")
    b.Charging, b.Full = status == "Charging", status == "Full"
    b.OnAC = mainsOnline()
    b.Cycles = int(readUint(dir, "cycle_count"))
    b.Voltage = float64(readUint(dir, "voltage_now")) / 1e6

    energyFull := readUint(dir, "energy_full")
    if energyFull > 0 && b.Voltage > 0 {
        b.FullCapacity   = int(float64(energyFull) / b.Voltage / 1000)
        b.DesignCapacity = int(float64(readUint(dir, "energy_full_design")) / b.Voltage / 1000)
        b.Capacity       = int(float64(readUint(dir, "energy_now")) / b.Voltage / 1000)
    } else {
        b.FullCapacity   = int(readUint(dir, "charge_full") / 1000)
        b.DesignCapacity = int(readUint(dir, "charge_full_design") / 1000)
        b.Capacity       = int(readUint(dir, "charge_now") / 1000)
    }
    if b.DesignCapacity > 0 {
        b.Health = min(1, float64(b.FullCapacity)/float64(b.DesignCapacity))
    }

    if p := readUint(dir, "power_now"); p > 0 {
        b.Power = float64(p) / 1e6
    } else {
        b.Power = float64(readUint(dir, "current_now")) / 1e6 * b.Voltage
    }
    if !b.Charging { b.Power = -b.Power }
    if b.Power < 0 && b.Capacity > 0 {
        hours := float64(b.Capacity) / 1000 * b.Voltage / -b.Power
        b.TimeToEmpty = int64(hours * 3.6e12)
    }
    if b.Health > 0 && b.Health < 0.8 {
        b.Condition = "Service Recommended"
    } else {
        b.Condition = "Normal"
    }
    return b
}

// ---------------- macOS ----------------
func (d *darwin) sampleCPU() {
    var count, infoCount uint32
    var info uintptr
    hostProcessorInfo(machHostSelf(), processorCPULoadInfo, // = 2
                      &count, &info, &infoCount)
    // info 是 count*4 个 uint32：USER SYSTEM IDLE NICE
    defer vmDeallocate(machTaskSelf(), info, uintptr(infoCount)*4)
    // 每核 Δ 后: usage = 1 - idle/total
}

func (d *darwin) readBattery() *Battery {
    svc := ioService("AppleSmartBattery")
    if svc == 0 { return nil }
    b := &Battery{
        Percent:        min(100, propF(svc, "CurrentCapacity")/
                                 max(1, propF(svc, "MaxCapacity"))*100),
        Cycles:         int(propI(svc, "CycleCount")),
        Voltage:        propF(svc, "Voltage") / 1000,
        Amperage:       propF(svc, "Amperage") / 1000,
        Temperature:    propF(svc, "Temperature") / 100,
        Charging:       propB(svc, "IsCharging"),
        OnAC:           propB(svc, "ExternalConnected"),
        Full:           propB(svc, "FullyCharged"),
    }
    b.DesignCapacity = int(firstPositive(propI(svc, "DesignCapacity"),
                                         propI(svc, "NominalChargeCapacity")))
    b.FullCapacity = int(firstPositive(propI(svc, "AppleRawMaxCapacity"),
                                       propI(svc, "NominalChargeCapacity"),
                                       propI(svc, "FullChargeCapacity"),
                                       propI(svc, "MaxCapacity")))
    b.Capacity = int(firstPositive(propI(svc, "AppleRawCurrentCapacity"),
                                   propI(svc, "RemainingCapacity"),
                                   propI(svc, "CurrentCapacity")))
    b.Power = b.Voltage * b.Amperage
    b.Health = min(1, float64(b.FullCapacity)/float64(b.DesignCapacity))
    if !b.OnAC {
        b.TimeToEmpty = validMinutes(propI(svc, "AvgTimeToEmpty")) * 60e9
    }
    if b.Charging {
        b.TimeToFull = validMinutes(propI(svc, "AvgTimeToFull")) * 60e9
    }
    if watts := propI(svc, "AdapterDetails/Watts"); b.OnAC && watts > 0 {
        b.AdapterWatts = int(watts)
        b.AdapterName  = propS(svc, "AdapterDetails/Name")
    }
    if v := propI(svc, "PowerTelemetryData/SystemLoad"); v > 0 {
        snapshot.Power = float64(v) / 1000   // mW → W
    } else if v := propI(svc, "PowerTelemetryData/SystemPowerIn"); v > 0 {
        snapshot.Power = float64(v) / 1000
    }
    return b
}

// ---------------- Windows ----------------
func (w *win) sampleCPU() {
    n := int(w.procCount) // GetSystemInfo → dwNumberOfProcessors
    buf := make([]sysProcPerfInfo, n)   // 48 bytes each
    ntQuerySystemInformation(8, unsafe.Pointer(&buf[0]),
                             uint32(n*48), &ret)
    for i := range buf {
        d := buf[i]
        idle := d.IdleTime - w.prev[i].idle
        kernel := d.KernelTime - w.prev[i].kernel
        user := d.UserTime - w.prev[i].user
        total := kernel + user
        if total == 0 { continue }
        core.Usage  = float64(total-idle) / float64(total)
        core.System = float64(kernel-idle) / float64(total)
        core.User   = float64(user) / float64(total)
    }
}

func (w *win) readBattery() *Battery {
    var s systemPowerStatus
    if !getSystemPowerStatus(&s) { return nil }
    if s.BatteryLifePercent == 255 { return nil }
    return &Battery{
        Percent: float64(s.BatteryLifePercent),
        OnAC:    s.ACLineStatus == 1,
        Charging: s.BatteryFlag&8 != 0,
    }
}
```

## 7. 差异、限制与坑

| 项 | 观察 |
| --- | --- |
| macOS 传感器 | 私有 SPI：`IOHIDEventSystemClient`、SMC、IOReport、`_LSCopyApplicationInformation`；分发需签名/entitlements |
| macOS 每进程 GPU | `IOUserClientCreator` + `accumulatedGPUTime`，Apple GPU 专用 |
| macOS 每进程网络 | 子进程 `nettop` + PTY 文本解析，系统版本敏感 |
| macOS 时间单位 | 电池剩余时间以分钟上报，Pulse 转纳秒 |
| Windows 电池 | 只有百分比/AC/剩余时间；无健康度、循环、设计容量 |
| Windows GPU 显存 | 只有适配器级 Dedicated/Shared；未用 GPU Process Memory 计数器 |
| Windows 进程命令行 | `NtQueryInformationProcess(ProcessCommandLineInformation)`，需权限 |
| Windows 温度 | 依赖 PDH 热区实例；不少机器无实例或名称不含 CPU/GPU |
| Linux 每进程 GPU | 依赖内核 DRM fdinfo，AMD/Intel 较全；NVIDIA 靠 NVML |
| 每进程网络 | 只有 macOS 有（nettop）；Linux/Windows 只能把连接归属到进程，没有该进程的字节速率 |
| Linux 整机功率 | 仅 Intel RAPL（`intel-rapl:0`）；AMD/ARM 无 |
| 共同 | 首帧无速率基线；速率对采样间隔敏感；`PressureLevel` 语义平台不同 |

### 置信度备注

| 结论 | 置信度 |
| --- | --- |
| 三平台 CPU/内存/磁盘/网络/电池/GPU 的主数据源 | 高（字符串 + 调用 + 常量） |
| Linux 内存各项加减、电池单位换算 | 高（逐指令核对） |
| macOS 内存页计数映射与 Free = Total - Used | 高（逐指令核对） |
| macOS 电池百分比/健康度/功率/时间换算 | 高（逐指令核对） |
| macOS `Snapshot.Power` = SystemLoad（或 SystemPowerIn）/1000 | 高（指令 + 常量） |
| macOS 每进程 Power = Δri_energy_nj/Δt | 中（rusage 版本为 6，字段按偏移推断） |
| Windows 内存 Cached/Wired/Compressed/App 与 commit 换算 | 高（逐指令核对） |
| Windows 每进程磁盘 IO 来自 SYSTEM_PROCESS_INFORMATION 计数器 | 中（结构体标准，未逐偏移定位） |

## 8. 自建同类工具时的映射建议

- 跨平台基础：Rust `sysinfo` 覆盖 CPU/内存/磁盘/网络/进程，但 GPU/电池/传感器不足；Go 可用 `gopsutil` + 平台专用代码。
- GPU：
  - Linux：`/sys/class/drm` + `fdinfo`（AMD/Intel）、NVML（NVIDIA）、`amdgpu` sysfs。
  - Windows：PDH GPU Engine 是唯一通用的“按进程”来源；显存用 `GPU Adapter Memory` 或 DXGI `QueryVideoMemoryInfo`。
  - macOS：`IOAccelerator` 的 `PerformanceStatistics` + `accumulatedGPUTime`；新系统优先 `IOReport`。
- 电池：
  - macOS：`IOPSCopyPowerSourcesInfo` + `AppleSmartBattery`；
  - Linux：`power_supply`；
  - Windows：`GetSystemPowerStatus`；健康度需 `IOCTL_BATTERY_QUERY_INFORMATION`（本项目未用）。
- 温度：Linux hwmon/thermal；Windows PDH 热区；macOS SMC/HID（私有接口）。
- 速率：统一“计数器 + 真实时间差”；首帧只建基线；界面显示前再乘 100。

## 附录 A：函数 → 数据源对照

| 函数（恢复名） | 数据源 |
| --- | --- |
| `(*linux).sampleCPU` | `/proc/stat` |
| `(*linux).sampleMemory` | `/proc/meminfo`、`/proc/vmstat`、`/proc/pressure/memory` |
| `(*linux).sampleDisk` | `/proc/diskstats`、`/sys/block/*` |
| `linuxVolumes` | `/proc/mounts`、`statfs` |
| `(*linux).sampleNetwork` | `/proc/net/dev`、`/sys/class/net/*` |
| `linuxBattery` | `/sys/class/power_supply/*` |
| `(*linux).samplePower` | `/sys/class/powercap/intel-rapl:0/energy_uj` |
| `linuxThermal` / `linuxTemperatures` | `/sys/class/thermal/*`、`/sys/class/hwmon/*` |
| `(*linux).sampleGPUs` | DRM sysfs + fdinfo + NVML |
| `(*linux).sampleProcesses` | `/proc/*/stat|status|cmdline|io|exe` |
| `socketPorts` | `/proc/net/{tcp,tcp6,udp,udp6}` + fd |
| `linuxAwake` | `/run/systemd/inhibit/*` |
| `(*darwin).sampleCPU` | `host_processor_info(2)` |
| `(*darwin).sampleMemory` | `host_statistics64`、`vm.swapusage`、`kern.memorystatus_*` |
| `(*darwin).sampleDisk` | `IOBlockStorageDriver/Statistics` |
| `readVolumes` | `getfsstat` |
| `(*darwin).readInterfaces` | `sysctl NET_RT_IFLIST2` |
| `(*netTop).start/read` | `/usr/bin/nettop` + PTY |
| `readGPUs` | `IOAccelerator/PerformanceStatistics` |
| `readGPUTimes` | `IOAccelerator/accumulatedGPUTime` |
| `(*gpuClock).init/read` | `libIOReport`（GPU Stats） |
| `gpuFreqs` | `IODeviceTree:/arm-io/pmgr` + `voltage-states9` |
| `readBattery` | `AppleSmartBattery` + `IOPSCopyPowerSourcesInfo` |
| `(*procState).sample` | `kern.proc.all`、`ps`、`proc_pidinfo`、`proc_pid_rusage` |
| `darwinAwake` | `IOPMCopyAssertionsByProcess` |
| `(*win).sampleCPU` | `NtQuerySystemInformation(8)` |
| `(*win).sampleMemory` | `GlobalMemoryStatusEx`、`GetPerformanceInfo` |
| `(*win).sampleDisk` | `DeviceIoControl(IOCTL_DISK_PERFORMANCE)` |
| `windowsVolumes` | `GetLogicalDrives`、`GetVolumeInformation`、`GetDiskFreeSpaceEx` |
| `(*win).sampleNetwork` | `GetIfTable2Ex`、`GetIfEntry2` |
| `(*win).sampleGPU` | PDH GPU Engine / Adapter Memory + 热区 |
| `windowsBattery` | `GetSystemPowerStatus` |
| `(*win).sampleProcesses` | `NtQuerySystemInformation(5)` + Token + `EnumWindows` |

## 附录 B：复现步骤

```sh
# 1) 取发布物
base=https://github.com/egoist/pulse-feedback/releases/download/v0.1.31
curl -LO $base/pulse-0.1.31-linux-amd64.tar.gz
curl -LO $base/pulse-0.1.31-windows-amd64.tar.gz
curl -LO $base/pulse-0.1.31-darwin-arm64.tar.gz
tar xzf pulse-0.1.31-linux-amd64.tar.gz
tar xzf pulse-0.1.31-windows-amd64.tar.gz
tar xzf pulse-0.1.31-darwin-arm64.tar.gz

# 2) 查看构建信息
go version -m pulse-0.1.31-linux-amd64/pulse
go version -m pulse-0.1.31-windows-amd64/Pulse.exe
go version -m pulse-0.1.31-darwin-arm64/Pulse.app/Contents/MacOS/Pulse

# 3) 恢复符号（自写 debug/gosym；或 redress）
redress packages pulse-0.1.31-linux-amd64/pulse -v
redress types struct pulse-0.1.31-linux-amd64/pulse

# 4) 反汇编 + 字符串交叉
objdump -d -M intel pulse-0.1.31-linux-amd64/pulse | less
strings -a pulse-0.1.31-linux-amd64/pulse | grep -E '/(proc|sys)/'
llvm-objdump -d Pulse.app/Contents/MacOS/Pulse | less
objdump -d -M intel Pulse.exe | less
```
