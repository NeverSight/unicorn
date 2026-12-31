/* Modified by NeverD contributors, 2026-12-31:
 * transfer each environment field and operand in guest order. */
/* Original x87 pointer and opcode regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

/* As both core types of an Intel Core i9-13900H show: every non-control x87
 * instruction records its address in FIP, FNOP included, but not FNSTSW.
 * The last opcode is recorded only by an instruction that raises an
 * unmasked exception, and on processors with FDP_EXCPTN_ONLY, such as the
 * Raptor Lake model, so is the data pointer; FCS and FDS read as zero.
 * FNSTENV masks every exception after it stores, and FXSAVE, FXRSTOR and
 * FLDENV keep the pointers and the opcode. */
static const uint64_t Code = 0x1000, Data = 0x10000;

static uc_engine *run(int Model, uint16_t Control, const uint8_t *Bytes,
                      size_t Size, uint32_t Env[7])
{
    uc_engine *UC = NULL;
    uint64_t Rbx = Data;
    const double One = 1.0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    if (Model >= 0) {
        OK(uc_ctl_set_cpu_model(UC, Model));
    }
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Bytes, Size));
    OK(WRITE_VALUES(UC, Data + 0x48, &One, sizeof(One)));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(UC, UC_X86_REG_FPCW, &Control));
    OK(uc_emu_start(UC, Code, Code + Size, 0, 0));
    OK(READ_VALUES(UC, Data, Env, 7 * sizeof(uint32_t)));
    return UC;
}

static void OpcodeAndDataOnlyOnUnmaskedExceptions(void)
{
    /* fldpi; fadd qword [rbx+0x48]; fnstenv [rbx] */
    static const uint8_t Add[] = {0xd9, 0xeb, 0xdc, 0x43, 0x48, 0xd9, 0x33};
    /* fld1; fldz; fdivr st1, st0; fnstenv [rbx] */
    static const uint8_t Divide[] = {0xd9, 0xe8, 0xd9, 0xee, 0xdc,
                                     0xf9, 0xd9, 0x33};
    uint16_t Control, Status;
    uint32_t Env[7];
    uc_engine *UC;

    /* Masked: FIP only. */
    UC = run(UC_CPU_X86_RAPTORLAKE, 0x37f, Add, sizeof(Add), Env);
    TEST_CHECK(Env[3] == Code + 2 && (Env[4] >> 16) == 0 && Env[5] == 0);
    OK(uc_close(UC));

    /* PE unmasked: the opcode DC 43 and the operand's address too; FNSTENV
     * then masks every exception, which clears ES. */
    UC = run(UC_CPU_X86_RAPTORLAKE, 0x35f, Add, sizeof(Add), Env);
    TEST_CHECK(Env[3] == Code + 2);
    TEST_CHECK((Env[4] & 0xffff) == 0 && (Env[4] >> 16) == 0x443);
    TEST_CHECK(Env[5] == Data + 0x48 && (Env[6] & 0xffff) == 0);
    TEST_CHECK((Env[1] & 0x80) != 0);
    OK(uc_reg_read(UC, UC_X86_REG_FPCW, &Control));
    OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
    TEST_CHECK(Control == 0x37f && !(Status & 0x8080));
    TEST_MSG("fip %x fcs/fop %x fdp %x fcw %x fsw %x", Env[3], Env[4], Env[5],
             Control, Status);
    OK(uc_close(UC));

    /* ZE unmasked in a register form: the opcode, no data pointer. */
    UC = run(UC_CPU_X86_RAPTORLAKE, 0x37b, Divide, sizeof(Divide), Env);
    TEST_CHECK(Env[3] == Code + 4 && (Env[4] >> 16) == 0x4f9 && Env[5] == 0);
    TEST_MSG("fip %x fcs/fop %x fdp %x", Env[3], Env[4], Env[5]);
    OK(uc_close(UC));

    /* Without FDP_EXCPTN_ONLY every memory operand records its address. */
    UC = run(-1, 0x37f, Add, sizeof(Add), Env);
    TEST_CHECK(Env[5] == Data + 0x48 && (Env[4] >> 16) == 0);
    OK(uc_close(UC));
}

static void InstructionPointer(void)
{
    /* fnop; fnstenv [rbx] */
    static const uint8_t Fnop[] = {0xd9, 0xd0, 0xd9, 0x33};
    /* fld1; fnstsw ax; fnstenv [rbx] */
    static const uint8_t Fnstsw[] = {0xd9, 0xe8, 0xdf, 0xe0, 0xd9, 0x33};
    uint32_t Env[7];
    uc_engine *UC;

    UC = run(UC_CPU_X86_RAPTORLAKE, 0x37f, Fnop, sizeof(Fnop), Env);
    TEST_CHECK(Env[3] == Code);
    OK(uc_close(UC));
    UC = run(UC_CPU_X86_RAPTORLAKE, 0x37f, Fnstsw, sizeof(Fnstsw), Env);
    TEST_CHECK(Env[3] == Code);
    TEST_MSG("fip %x", Env[3]);
    OK(uc_close(UC));
}

static void SavesAndRestoresKeepThem(void)
{
    /* fldpi; fadd qword [rbx+0x48] with PE unmasked; fxsave [rbx+0x200];
     * fninit; fxrstor [rbx+0x200]; fnstenv [rbx] */
    static const uint8_t Code1[] = {0xd9, 0xeb, 0xdc, 0x43, 0x48, 0x0f,
                                    0xae, 0x83, 0x00, 0x02, 0x00, 0x00,
                                    0xdb, 0xe3, 0x0f, 0xae, 0x8b, 0x00,
                                    0x02, 0x00, 0x00, 0xd9, 0x33};
    /* fldenv [rbx+0x100]; fnstenv [rbx] */
    static const uint8_t Code2[] = {0xd9, 0xa3, 0x00, 0x01, 0x00,
                                    0x00, 0xd9, 0x33};
    const uint32_t Image[7] = {0xffff037f, 0xffff0000, 0xffffffff,
                               0x12345678, 0x05ab0000, 0x9abcdef0,
                               0xffff0000};
    uint16_t Fop;
    uint32_t Env[7];
    uc_engine *UC;

    UC = run(UC_CPU_X86_RAPTORLAKE, 0x35f, Code1, sizeof(Code1), Env);
    OK(READ_VALUES(UC, Data + 0x206, &Fop, sizeof(Fop)));
    TEST_CHECK(Fop == 0x443);
    TEST_CHECK(Env[3] == Code + 2 && (Env[4] >> 16) == 0x443 &&
               Env[5] == Data + 0x48);
    TEST_MSG("fop %x fip %x fcs/fop %x fdp %x", Fop, Env[3], Env[4], Env[5]);
    OK(uc_close(UC));

    UC = NULL;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_ctl_set_cpu_model(UC, UC_CPU_X86_RAPTORLAKE));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Code, Code2, sizeof(Code2)));
    OK(WRITE_VALUES(UC, Data + 0x100, Image, sizeof(Image)));
    {
        uint64_t Rbx = Data;
        OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    }
    OK(uc_emu_start(UC, Code, Code + sizeof(Code2), 0, 0));
    OK(READ_VALUES(UC, Data, Env, sizeof(Env)));
    TEST_CHECK(Env[3] == 0x12345678 && (Env[4] >> 16) == 0x5ab &&
               Env[5] == 0x9abcdef0);
    TEST_MSG("fip %x fcs/fop %x fdp %x", Env[3], Env[4], Env[5]);
    OK(uc_close(UC));
}

TEST_LIST = {{"OpcodeAndDataOnlyOnUnmaskedExceptions",
              OpcodeAndDataOnlyOnUnmaskedExceptions},
             {"InstructionPointer", InstructionPointer},
             {"SavesAndRestoresKeepThem", SavesAndRestoresKeepThem},
             {NULL, NULL}};
