"""Run the pinned A002 read handlers against the Classic protocol's complete frames."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

SHA = "d2dee5491acbe1d3cec93b5b293630bd83daf8e1"


def source(root, name):
    p = next((root / "Code").rglob(name))
    text = p.read_bytes().decode("gb18030", errors="replace")
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)


def item(text, start, semicolon=False):
    hit = re.search(start, text, flags=re.M)
    if not hit:
        raise ValueError(start)
    opening = text.index("{", hit.start())
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[hit.start():end] + (";" if semicolon else "")


def reference_code(root):
    header = source(root, "Sci_Upper.h")
    parts = [item(header, rf"^(enum|struct|union)\s+{name}\s*\{{", True)
             for name in ("RS485_CMD_E", "RS485MSG", "SOC_CAL_ELEMENT_UPPER",
                          "MDLCHGFAULT_BITS", "MDLCHGFAULT_REG", "stCell_Info")]
    for file, name in (("DataDeal.h", "OTHER_ELEMENT"), ("Fault.h", "PRT_E2ROM_PARAS"),
                       ("System_Monitor.h", "SYSTEM_ERROR"), ("Heat_Cool.h", "HEAT_COOL_ELEMENT")):
        parts.append(item(source(root, file), rf"^struct\s+{name}\s*\{{", True))
    parts.append(item(source(root, "ProductionID.h"), r"^typedef struct").replace(
        "}", "} PRODUCTION_ID_INFO;", 1))
    handlers = ("CRC_verify", "Sci_Deal_ReadRegs_0x03", "Sci_ACK_0x03_ReadRegs_LCD",
                "Sci_ACK_0x03_ReadRegs_Data", "Sci_ACK_0x03_RW_Data_Pro",
                "Sci_ACK_0x03_RW_Data_Cali", "Sci_ACK_0x03_RW_Data_Other",
                "Sci_ACK_0x03_RW_Data_OtherCanAdd", "Sci_ACK_0x03")
    sci = source(root, "Sci_Upper.c")
    definitions = [item(sci, rf"^void\s+{name}\s*\(") for name in handlers]
    definitions.insert(0, item(source(root, "LogRecord.c"), r"^void\s+Sci_ACK_0x03_ReadRegs_EventRecord\s*\("))
    definitions.insert(0, item(source(root, "PubFunc.c"), r"^UINT16\s+Sci_CRC16RTU\s*\("))
    return PREFIX + "\n".join(parts) + GLOBALS + "\n".join(definitions) + TEST


PREFIX = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef int8_t INT8;
typedef int16_t INT16;

#define TEMP_NUM 10
#define RS485_MAX_BUFFER_SIZE 251
#define RS485_ACK_POS 0
#define RS485_ACK_NEG 1
#define RS485_ERROR_CRC_ERROR 2
#define RS485_STA_TX_COMPLETE 3
#define RS485_SLAVE_ADDR 1
#define RS485_ADDR_RW_CALIB 0x2000
#define RS485_ADDR_RW_PORTECT 0x2100
#define RS485_ADDR_RW_OTHER 0x2200
#define RS485_ADDR_RW_OTHER_CANADD 0x2300
#define RS485_ADDR_RO_START0 0xd000
#define RS485_ADDR_RO_START1 0xd100
#define RS485_ADDR_RO_START2 0xd200
#define RS485_ADDR_RO_LCD 0xc000
#define Record_len 10
#define PRODUCT_ID_LENGTH_MAX 32
#define EVENT_RECORD_LENGTH 100
#define E2P_PARA_NUM_PROTECT 65
#define E2P_PARA_NUM_RTC 12
#define E2P_PARA_NUM_OTHER_ELEMENT1 32
#define E2P_PARA_NUM_HEAT_COOL 24
#define KB_NUM 47
#define SOC_TABLE_SIZE 42
#define CompensateNUM 16
#define OPEN 1
enum { SOC_TABLE_TEST, SOC_TABLE_LIFEPO, SOC_TABLE_TERNARYLI, SOC_TABLE_LIFEPO2 };
"""
GLOBALS = r"""
UINT8 g_u8SCITxBuff[251], BMS_LOG_RECORD[100][2], BMS_LOG_POINT;
struct stCell_Info g_stCellInfoReport;
struct SYSTEM_ERROR System_ErrFlag;
struct PRT_E2ROM_PARAS PRT_E2ROMParas;
struct OTHER_ELEMENT OtherElement;
struct HEAT_COOL_ELEMENT Heat_Cool_Element;
PRODUCTION_ID_INFO ProductionInfor;
UINT16 Fault_record_First2[10], Fault_record_Second2[10], Fault_record_Third2[10];
UINT16 Fault_record_Third[10], RTC_Fault_record_Third[10][6];
UINT8 FaultPoint_First2=1, FaultPoint_Second2=1, FaultPoint_Third2=1, FaultPoint_Third=1;
struct {UINT32 all;} SystemStatus={0x140c}, System_OnOFF_Func={0x0285};
UINT16 g_u16CalibCoefK[47], SOC_Table_Set[42], CopperLoss[16], CopperLoss_Num[16];
UINT16 SOC_Table_LiFePO[42], SocTable_TernaryLi[42];
INT16 g_i16CalibCoefB[47];
"""
TEST = r"""
static void setup(void)
{
    UINT16 report[63]={0};
    for (unsigned i=0;i<32;++i) report[i]=i<16 ? 3200+i : 61001;
    const UINT16 tail[]={3215,3200,16,1,15,5120,600,625,0,0,0,0,0,0,0,650,
        625,600,23,0,37,99,740,2000,2000,123,0x40,0x80,0x2000,0x21,8};
    memcpy(report+32,tail,sizeof(tail));
    assert(sizeof(g_stCellInfoReport)==sizeof(report));
    memcpy(&g_stCellInfoReport,report,sizeof(report));
    Fault_record_First2[0]=1; Fault_record_Second2[0]=15;
    Fault_record_Third2[0]=Fault_record_Third[0]=29;
    BMS_LOG_RECORD[0][0]=1;
    BMS_LOG_RECORD[1][0]=6; BMS_LOG_RECORD[1][1]=171; BMS_LOG_POINT=2;
    memcpy(ProductionInfor.BMS_SerialNumber,"SN-CLASSIC",10);
    memcpy(ProductionInfor.BMS_HardWareVersion,"HS-D008-24S100A-V1",18);
    memcpy(ProductionInfor.BMS_SoftWareVersion,"D008-Classic-1.0-dev",20);
    for (unsigned i=0;i<47;++i) {
        g_u16CalibCoefK[i]=1024+i; g_i16CalibCoefB[i]=(int)i-25;
    }
    UINT16 protect[65], other[32], heat[24];
    for (unsigned i=0;i<65;++i) protect[i]=100+i;
    for (unsigned i=0;i<32;++i) other[i]=0x500+i;
    other[24]=200; other[25]=123;
    for (unsigned i=0;i<24;++i) heat[i]=0x600+i;
    memcpy(&PRT_E2ROMParas,protect,sizeof(protect));
    memcpy(&OtherElement,other,sizeof(other));
    memcpy(&Heat_Cool_Element,heat,sizeof(heat));
    for (unsigned i=0;i<42;++i) SOC_Table_Set[i]=0x400+i;
    for (unsigned i=0;i<16;++i) {CopperLoss[i]=0x42a+i; CopperLoss_Num[i]=0x43a+i;}
}

int main(void)
{
    setup();
    unsigned byte;
    while (scanf("%2x",&byte)==1) {
        struct RS485MSG s={0};
        UINT8 *p=s.u16Buffer;
        p[0]=byte;
        for (unsigned i=1;i<8;++i) {
            assert(scanf("%2x",&byte)==1);
            p[i]=byte;
        }
        s.ptr_no=8;
        s.enRs485CmdType=RS485_CMD_READ_REGS;
        CRC_verify(&s);
        if (s.AckType==RS485_ACK_POS) Sci_Deal_ReadRegs_0x03(&s);
        Sci_ACK_0x03(&s);
        for (unsigned i=0;i<s.AckLenth;++i) printf("%02x",p[i]);
        putchar('\n');
    }
    return 0;
}
"""


def compare(source_root, firmware_test, compiler, env):
    sha = subprocess.check_output(["git", "-C", str(source_root), "rev-parse", "HEAD"], text=True).strip()
    if sha != SHA:
        raise ValueError(f"A002 reference must be {SHA}")
    pairs = [line.split() for line in subprocess.check_output(
        [str(firmware_test), "--reference"], env=env, text=True).splitlines()]
    commands = "\n".join(request for request, _ in pairs)
    with tempfile.TemporaryDirectory(prefix="d008-a002-wire-") as temporary:
        c = Path(temporary) / "a002.c"
        exe = Path(temporary) / ("a002.exe" if os.name == "nt" else "a002")
        c.write_text(reference_code(source_root), encoding="utf-8")
        subprocess.run([compiler, "-std=c99", "-O0", str(c), "-o", str(exe)],
                       check=True, cwd=temporary, env=env)
        replies = subprocess.check_output([str(exe)], input=commands, env=env, text=True).splitlines()
    assert len(replies) == len(pairs)
    for (request, actual), expected in zip(pairs, replies, strict=True):
        assert actual == expected, f"{request}: Classic={actual}, A002={expected}"
    print(f"PASS Classic RTU: {len(pairs)} complete response frames byte-identical to A002 {SHA[:8]}")


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("source", type=Path)
    cli.add_argument("classic_test", type=Path)
    cli.add_argument("compiler")
    args = cli.parse_args()
    env = dict(os.environ)
    env["PATH"] = str(Path(args.compiler).parent) + os.pathsep + env["PATH"]
    compare(args.source, args.classic_test, args.compiler, env)
