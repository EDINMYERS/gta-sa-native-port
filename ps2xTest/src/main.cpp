#include "MiniTest.h"
#include <cstdlib>
#include <filesystem>
#include <iostream>

void register_code_generator_tests();
void register_r5900_decoder_tests();
void register_elf_analyzer_tests();
void register_pad_input_tests();
void register_ps2_runtime_io_tests();
void register_ps2_runtime_kernel_tests();
void register_ps2_runtime_interrupt_tests();
void register_ps2_memory_tests();
void register_ps2_vu1_tests();
void register_ps2_vu1_fast_tests();
void register_ps2_vu_tests();
void register_ps2_gs_tests();
void register_ps2_iop_tests();
void register_ps2_sif_rpc_tests();
void register_ps2_sif_dma_tests();
void register_ps2_recompiler_tests();
void register_ps2_runtime_expansion_tests();
void register_ps2_float_semantics_tests();
void register_ps2_mmi_macro_tests();
void register_ps2_audio_stream_tests();
void reset_ps2_test_function_table();

int main()
{
    // The GS tests read local memory right after a draw. With several raster threads the CPU backend queues draws
    // until something needs them, so those reads came too early (25 false failures). Tests of the threading itself
    // choose their thread count through SetRasterThreads.
    if (!std::getenv("PS2X_GS_THREADS"))
    {
#if defined(_WIN32)
        _putenv_s("PS2X_GS_THREADS", "1");
#else
        setenv("PS2X_GS_THREADS", "1", 1);
#endif
    }

    // Keep the emulated memory card out of the user's Documents folder: tests that start MCSERV or
    // call sceMcInit before setting IoPaths would otherwise create <Documents>\GTA San Andreas User Files\PS2.
    if (!std::getenv("PS2X_MC0_DIR"))
    {
        std::error_code ec;
        const std::filesystem::path card = std::filesystem::temp_directory_path(ec) / "ps2x_tests_mc0";
#if defined(_WIN32)
        _wputenv_s(L"PS2X_MC0_DIR", card.wstring().c_str());
#else
        setenv("PS2X_MC0_DIR", card.c_str(), 1);
#endif
    }

    MiniTest::BeforeEach(reset_ps2_test_function_table);

    register_code_generator_tests();
    register_r5900_decoder_tests();
    register_elf_analyzer_tests();
    register_pad_input_tests();
    register_ps2_runtime_io_tests();
    register_ps2_runtime_kernel_tests();
    register_ps2_runtime_interrupt_tests();
    register_ps2_memory_tests();
    register_ps2_vu1_tests();
    register_ps2_vu1_fast_tests();
    register_ps2_vu_tests();
    register_ps2_gs_tests();
    register_ps2_iop_tests();
    register_ps2_sif_rpc_tests();
    register_ps2_sif_dma_tests();
    register_ps2_recompiler_tests();
    register_ps2_runtime_expansion_tests();
    register_ps2_float_semantics_tests();
    register_ps2_mmi_macro_tests();
    register_ps2_audio_stream_tests();
    int res = MiniTest::Run();
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(res);
}
