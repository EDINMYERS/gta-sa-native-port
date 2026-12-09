// Runtime symbols the GS sources reference that live outside the GS library under test.
namespace ps2vif1async
{
    // PS2X_VU1_ASYNC_VBLANK=lag is a runtime setting; the GS tests run without the VIF1/VU1 stage.
    bool displayLag() { return false; }
}
