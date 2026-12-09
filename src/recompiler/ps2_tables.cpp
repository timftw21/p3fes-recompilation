#include "recompiler/ps2_tables.h"

namespace p3fes::ps2 {

namespace {

struct Syscall {
    s32 number;
    std::string_view name;
};

// PS2SDK ee/kernel/include/syscallnr.h, using the named calls for the RFU060 and RFU061 aliases.
constexpr Syscall kSyscalls[] = {
    {1, "ResetEE"}, {2, "SetGsCrt"}, {4, "KExit"}, {5, "ResumeIntrDispatch"}, {6, "_LoadExecPS2"},
    {7, "_ExecPS2"}, {8, "ResumeT3IntrDispatch"}, {9, "RFU009"}, {10, "AddSbusIntcHandler"},
    {11, "RemoveSbusIntcHandler"}, {12, "Interrupt2Iop"}, {13, "SetVTLBRefillHandler"}, {14, "SetVCommonHandler"},
    {15, "SetVInterruptHandler"}, {16, "AddIntcHandler"}, {17, "RemoveIntcHandler"}, {18, "AddDmacHandler"},
    {19, "RemoveDmacHandler"}, {20, "_EnableIntc"}, {21, "_DisableIntc"}, {22, "_EnableDmac"}, {23, "_DisableDmac"},
    {24, "_SetAlarm"}, {25, "_ReleaseAlarm"}, {252, "SetAlarm"}, {254, "ReleaseAlarm"}, {-26, "_iEnableIntc"},
    {-27, "_iDisableIntc"}, {-28, "_iEnableDmac"}, {-29, "_iDisableDmac"}, {-30, "_iSetAlarm"},
    {-31, "_iReleaseAlarm"}, {-253, "iSetAlarm"}, {-255, "iReleaseAlarm"}, {32, "CreateThread"},
    {33, "DeleteThread"}, {34, "StartThread"}, {35, "ExitThread"}, {36, "ExitDeleteThread"}, {37, "TerminateThread"},
    {-38, "iTerminateThread"}, {39, "DisableDispatchThread"}, {40, "EnableDispatchThread"},
    {41, "ChangeThreadPriority"}, {-42, "iChangeThreadPriority"}, {43, "RotateThreadReadyQueue"},
    {-44, "_iRotateThreadReadyQueue"}, {45, "ReleaseWaitThread"}, {-46, "iReleaseWaitThread"}, {47, "GetThreadId"},
    {-47, "_iGetThreadId"}, {48, "ReferThreadStatus"}, {-49, "iReferThreadStatus"}, {50, "SleepThread"},
    {51, "WakeupThread"}, {-52, "_iWakeupThread"}, {53, "CancelWakeupThread"}, {-54, "iCancelWakeupThread"},
    {55, "SuspendThread"}, {-56, "_iSuspendThread"}, {57, "ResumeThread"}, {-58, "iResumeThread"}, {59, "RFU059"},
    {60, "SetupThread"}, {61, "SetupHeap"}, {62, "EndOfHeap"}, {64, "CreateSema"}, {65, "DeleteSema"},
    {66, "SignalSema"}, {-67, "iSignalSema"}, {68, "WaitSema"}, {69, "PollSema"}, {-70, "iPollSema"},
    {71, "ReferSemaStatus"}, {-72, "iReferSemaStatus"}, {-73, "iDeleteSema"}, {74, "SetOsdConfigParam"},
    {75, "GetOsdConfigParam"}, {76, "GetGsHParam"}, {77, "GetGsVParam"}, {78, "SetGsHParam"}, {79, "SetGsVParam"},
    {80, "CreateEventFlag"}, {81, "DeleteEventFlag"}, {82, "SetEventFlag"}, {83, "iSetEventFlag"}, {84, "xlaunch"},
    {85, "PutTLBEntry"}, {-85, "iPutTLBEntry"}, {86, "_SetTLBEntry"}, {-86, "iSetTLBEntry"}, {87, "GetTLBEntry"},
    {-87, "iGetTLBEntry"}, {88, "ProbeTLBEntry"}, {-88, "iProbeTLBEntry"}, {89, "ExpandScratchPad"}, {90, "Copy"},
    {91, "GetEntryAddress"}, {92, "EnableIntcHandler"}, {-92, "iEnableIntcHandler"}, {93, "DisableIntcHandler"},
    {-93, "iDisableIntcHandler"}, {94, "EnableDmacHandler"}, {-94, "iEnableDmacHandler"},
    {95, "DisableDmacHandler"}, {-95, "iDisableDmacHandler"}, {96, "KSeg0"}, {97, "EnableCache"},
    {98, "DisableCache"}, {99, "GetCop0"}, {100, "FlushCache"}, {102, "CpuConfig"}, {-103, "iGetCop0"},
    {-104, "iFlushCache"}, {105, "RFU105"}, {-106, "iCpuConfig"}, {107, "sceSifStopDma"}, {108, "SetCPUTimerHandler"},
    {109, "SetCPUTimer"}, {110, "SetOsdConfigParam2"}, {111, "GetOsdConfigParam2"}, {112, "GsGetIMR"},
    {-112, "iGsGetIMR"}, {113, "GsPutIMR"}, {-113, "iGsPutIMR"}, {114, "SetPgifHandler"}, {115, "SetVSyncFlag"},
    {116, "SetSyscall"}, {117, "_print"}, {118, "sceSifDmaStat"}, {-118, "isceSifDmaStat"}, {119, "sceSifSetDma"},
    {-119, "isceSifSetDma"}, {120, "sceSifSetDChain"}, {-120, "isceSifSetDChain"}, {121, "sceSifSetReg"},
    {122, "sceSifGetReg"}, {123, "_ExecOSD"}, {124, "Deci2Call"}, {125, "PSMode"}, {126, "MachineType"},
    {127, "GetMemorySize"}, {128, "_GetGsDxDyOffset"}, {130, "_InitTLB"}, {131, "FindAddress"},
    {133, "SetMemoryMode"}, {134, "GetMemoryMode"}, {135, "ExecPSX"},
};

struct Named {
    u32 offset;
    std::string_view name;
};

constexpr Named kGif[] = {{0x00, "GIF_CTRL"}, {0x10, "GIF_MODE"}, {0x20, "GIF_STAT"}, {0x40, "GIF_TAG0"},
                          {0x50, "GIF_TAG1"}, {0x60, "GIF_TAG2"}, {0x70, "GIF_TAG3"}, {0x80, "GIF_CNT"},
                          {0x90, "GIF_P3CNT"}, {0xa0, "GIF_P3TAG"}};
constexpr Named kVif[] = {{0x00, "STAT"},  {0x10, "FBRST"}, {0x20, "ERR"},   {0x30, "MARK"},  {0x40, "CYCLE"},
                          {0x50, "MODE"},  {0x60, "NUM"},   {0x70, "MASK"},  {0x80, "CODE"},  {0x90, "ITOPS"},
                          {0xa0, "BASE"},  {0xb0, "OFST"},  {0xc0, "TOPS"},  {0xd0, "ITOP"},  {0xe0, "TOP"},
                          {0x100, "R0"},   {0x110, "R1"},   {0x120, "R2"},   {0x130, "R3"},   {0x140, "C0"},
                          {0x150, "C1"},   {0x160, "C2"},   {0x170, "C3"}};
constexpr Named kDmaChannelRegs[] = {{0x00, "CHCR"}, {0x10, "MADR"}, {0x20, "QWC"},  {0x30, "TADR"},
                                     {0x40, "ASR0"}, {0x50, "ASR1"}, {0x80, "SADR"}};
constexpr Named kDmac[] = {{0xe000, "D_CTRL"}, {0xe010, "D_STAT"},  {0xe020, "D_PCR"},     {0xe030, "D_SQWC"},
                           {0xe040, "D_RBSR"}, {0xe050, "D_RBOR"},  {0xe060, "D_STADR"},   {0xf520, "D_ENABLER"},
                           {0xf590, "D_ENABLEW"}};
constexpr Named kGs[] = {{0x0000, "PMODE"},  {0x0010, "SMODE1"},  {0x0020, "SMODE2"},  {0x0030, "SRFSH"},
                         {0x0040, "SYNCH1"}, {0x0050, "SYNCH2"},  {0x0060, "SYNCV"},   {0x0070, "DISPFB1"},
                         {0x0080, "DISPLAY1"}, {0x0090, "DISPFB2"}, {0x00a0, "DISPLAY2"}, {0x00b0, "EXTBUF"},
                         {0x00c0, "EXTDATA"}, {0x00d0, "EXTWRITE"}, {0x00e0, "BGCOLOR"}, {0x1000, "CSR"},
                         {0x1010, "IMR"},    {0x1040, "BUSDIR"},  {0x1080, "SIGLBLID"}};

std::string_view find_named(std::span<const Named> table, u32 offset) {
    for (const Named& n : table)
        if (n.offset == offset) return n.name;
    return {};
}

}  // namespace

std::string_view syscall_name(s32 number) {
    for (const Syscall& s : kSyscalls)
        if (s.number == number) return s.name;
    return {};
}

std::optional<HardwareRegister> hardware_register(u32 address) {
    // kseg0 and kseg1 mirror the physical space; the kernel maps 0x10000000-0x13ffffff one to one for user mode.
    const u32 a = (address >= 0x80000000u && address < 0xc0000000u) ? (address & 0x1fffffff) : address;
    const u32 align = a & ~0xfu;
    if (a >= 0x10000000 && a < 0x10002000) {
        static constexpr std::string_view regs[4] = {"COUNT", "MODE", "COMP", "HOLD"};
        const u32 timer = (a - 0x10000000) / 0x800;
        const u32 r = (a & 0x7ff) / 0x10;
        const bool present = r < (timer < 2 ? 4u : 3u) && (a & 0xf) == 0;
        return HardwareRegister{"TIMER", present ? std::format("T{}_{}", timer, regs[r]) : std::string()};
    }
    if (a >= 0x10002000 && a < 0x10003000) {
        static constexpr Named ipu[] = {{0x00, "IPU_CMD"}, {0x10, "IPU_CTRL"}, {0x20, "IPU_BP"}, {0x30, "IPU_TOP"}};
        return HardwareRegister{"IPU", std::string(find_named(ipu, align - 0x10002000))};
    }
    if (a >= 0x10003000 && a < 0x10003800)
        return HardwareRegister{"GIF", std::string(find_named(kGif, align - 0x10003000))};
    if (a >= 0x10003800 && a < 0x10003c00) {
        const u32 offset = align - 0x10003800;
        const auto n = (offset >= 0xa0 && offset <= 0xc0) || offset == 0xe0 ? std::string_view{} : find_named(kVif, offset);
        return HardwareRegister{"VIF0", n.empty() ? std::string() : "VIF0_" + std::string(n)};
    }
    if (a >= 0x10003c00 && a < 0x10004000) {
        const std::string_view n = find_named(kVif, align - 0x10003c00);
        return HardwareRegister{"VIF1", n.empty() ? std::string() : "VIF1_" + std::string(n)};
    }
    if (a >= 0x10004000 && a < 0x10005000) return HardwareRegister{"VIF0", "VIF0_FIFO"};
    if (a >= 0x10005000 && a < 0x10006000) return HardwareRegister{"VIF1", "VIF1_FIFO"};
    if (a >= 0x10006000 && a < 0x10007000) return HardwareRegister{"GIF", "GIF_FIFO"};
    if (a >= 0x10007000 && a < 0x10008000)
        return HardwareRegister{"IPU", align == 0x10007000 ? "IPU_out_FIFO" : align == 0x10007010 ? "IPU_in_FIFO" : ""};
    if (a >= 0x10008000 && a < 0x1000e000) {
        struct Channel {
            u32 base;
            std::string_view prefix;
        };
        static constexpr Channel channels[] = {{0x10008000, "D0"}, {0x10009000, "D1"}, {0x1000a000, "D2"},
                                               {0x1000b000, "D3"}, {0x1000b400, "D4"}, {0x1000c000, "D5"},
                                               {0x1000c400, "D6"}, {0x1000c800, "D7"}, {0x1000d000, "D8"},
                                               {0x1000d400, "D9"}};
        for (int i = 9; i >= 0; --i)
            if (a >= channels[i].base) {
                const u32 offset = align - channels[i].base;
                if ((offset == 0x30 && !(i <= 2 || i == 4 || i == 6 || i == 9)) ||
                    ((offset == 0x40 || offset == 0x50) && i > 2) || (offset == 0x80 && i < 8))
                    return HardwareRegister{"DMAC", ""};
                const std::string_view r = find_named(kDmaChannelRegs, offset);
                return HardwareRegister{"DMAC",
                                        r.empty() ? std::string() : std::format("{}_{}", channels[i].prefix, r)};
            }
    }
    if (a >= 0x1000e000 && a < 0x1000f000)
        return HardwareRegister{"DMAC", std::string(find_named(kDmac, align - 0x10000000))};
    if (a >= 0x1000f000 && a < 0x1000f100) {
        return HardwareRegister{"INTC", align == 0x1000f000 ? "I_STAT" : align == 0x1000f010 ? "I_MASK" : ""};
    }
    if (a >= 0x1000f200 && a < 0x1000f300) {
        static constexpr Named sif[] = {{0x00, "SB_MSCOM"}, {0x10, "SB_SMCOM"}, {0x20, "SB_MSFLG"},
                                        {0x30, "SB_SMFLG"}, {0x40, "SB_CTRL"}};
        return HardwareRegister{"SIF", std::string(find_named(sif, align - 0x1000f200))};
    }
    if (a >= 0x1000f500 && a < 0x1000f600)
        return HardwareRegister{"DMAC", std::string(find_named(kDmac, align - 0x10000000))};
    if (a >= 0x1000f000 && a < 0x10010000) return HardwareRegister{"MISC", ""};
    if (a >= 0x11000000 && a < 0x11001000) return HardwareRegister{"VU0", "VU0_MICRO"};
    if (a >= 0x11004000 && a < 0x11005000) return HardwareRegister{"VU0", "VU0_MEM"};
    if (a >= 0x11008000 && a < 0x1100c000) return HardwareRegister{"VU1", "VU1_MICRO"};
    if (a >= 0x1100c000 && a < 0x11010000) return HardwareRegister{"VU1", "VU1_MEM"};
    if (a >= 0x11000000 && a < 0x11010000) return HardwareRegister{"VU", ""};
    if (a >= 0x12000000 && a < 0x12002000)
        return HardwareRegister{"GS", std::string(find_named(kGs, align - 0x12000000))};
    if (a >= 0x1f800000 && a < 0x1f900000) return HardwareRegister{"IOP_IO", ""};
    return std::nullopt;
}

bool hardware_hooked(const HardwareRegister& reg, u32 size) {
    if (reg.name.empty()) return false;
    if (reg.unit == "GS") return size == 8 || size == 4; // a word store writes the low half of the register
    if (reg.unit == "INTC") return size == 4 && (reg.name == "I_STAT" || reg.name == "I_MASK");
    if (reg.unit == "VIF0" || reg.unit == "VIF1") return size == 4 && reg.name.ends_with("_ERR");
    if (reg.unit != "DMAC" || size != 4) return false;
    if (reg.name.starts_with("D_")) return true;
    if (reg.name.starts_with("D8_") || reg.name.starts_with("D9_"))
        return !reg.name.ends_with("ASR0") && !reg.name.ends_with("ASR1");
    return false;
}

}  // namespace p3fes::ps2
