#ifndef PS2_CORES_H
#define PS2_CORES_H

// Four threads do nearly all the work and hand each other their data: the game, VIF1 with VU1, GIF with the GS, and the renderer.
// Left to Windows they move about and share a core with each other or with the driver; on a processor with two groups of cores the
// data goes through memory from one group to the other. So each gets a core of its own, all four in one group (one L3 cache), and
// everything else in this program the other cores. GTA SA with burning cars, no frame cap, Ryzen 7 3700X: 60 fps before, 77 with it.
//
// Only with eight cores or more (Windows). PS2X_CORES: 1 (default) on, 0 off.
namespace ps2x_cores
{
    enum class Role
    {
        Game,
        Vu1,
        Gs,
        Renderer
    };

    // The calling thread has this role from now on.
    void claim(Role role) noexcept;
}

#endif
