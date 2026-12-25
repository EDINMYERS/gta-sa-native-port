// [Widescreen 16:9] data patches from pcsx2_SLUS-20946_2C6BE434.pnach.txt: {address, bytes, value}
    {0x7004EFu, 1u, 0x1u}, // Widescreen fix by PeterDelta
    {0x664384u, 4u, 0x3ECCCCCDu}, // Wanted Width
    {0x664390u, 4u, 0x3EF5C28Fu}, // Wanted Shadow Width
    {0x663EC8u, 4u, 0x3E800000u}, // Ammo Width
    {0x664348u, 4u, 0x3ECCCCCDu}, // Money Width
    {0x6643D8u, 4u, 0x3ECCCCCDu}, // Subtitles Width
    {0x663DF4u, 4u, 0x3EB33333u}, // Help box Width
// Not from the pnach: other texts that are stretched by 4/3 with 16:9. Width x 0.75; each constant is read as a text width only.
    {0x66441Cu, 4u, 0x3FA33333u}, // Menu page title Width (1.7, read at 0x234694)
    {0x664414u, 4u, 0x3EBC28F6u}, // Menu question and briefs text Width (0.49, 0x2347A0, 0x239950)
    {0x664418u, 4u, 0x3EA147AEu}, // Menu entry and gallery text Width (0.42, 0x234A18, 0x23687C)
    {0x663A64u, 4u, 0x3ED70A3Du}, // Menu value, gallery and disc message Width (0.56, 0x235524, 0x236AC4, 0x23EC78)
    {0x6643E0u, 4u, 0x3EB22D0Eu}, // Subtitles Width beside the large radar (0.464, 0x2AF0AC)
// Not from the pnach: sprites of a place in the world (lamp glow, stars, low clouds, flashes). The graphics program at 0x5CBA50 adds their
// width and height, turned by their angle, to the place on the 640 x 448 picture. With 16:9 they came out 1.086 x as wide and 0.814 x as high
// as with 4:3: the picture shows 4/3 more to the sides, and the game takes 70 / field of view into the size, which the patch sets to 86.
// Here the parts of the turned size that go to x are taken x 0.75 * 86/70, those that go to y x 86/70: the size of 4:3, at every angle.
// (The pnach does the same for the moon with 0x2ECAF0 and 0x2ECB40.) vf27 is free in this program; x = 86/70, y = 0.75 * 86/70.
    {0x5CBAD0u, 4u, 0x3F9D41D4u}, // pc 0x080 loi 86/70
    {0x5CBAD4u, 4u, 0x819FF7A8u}, //          with the I bit
    {0x5CBADCu, 4u, 0x010006E2u}, // pc 0x088 addi.x vf27, vf00, I
    {0x5CBAF8u, 4u, 0x3F6BE2BEu}, // pc 0x0a8 loi 0.75 * 86/70
    {0x5CBAFCu, 4u, 0x81DD212Au}, //          with the I bit
    {0x5CBB04u, 4u, 0x008006E2u}, // pc 0x0b0 addi.y vf27, vf00, I
    {0x5CBB8Cu, 4u, 0x0106D9DAu}, // pc 0x138 mulz.x vf07, vf27, vf06z  (was addz.x vf07, vf00, vf06z: sin, for y)
    {0x5CBBBCu, 4u, 0x0086D9DBu}, // pc 0x168 mulw.y vf07, vf27, vf06w  (was addw.y vf07, vf00, vf06w: cos, for x)
    {0x5CBBF4u, 4u, 0x005B3199u}, // pc 0x1a0 muly.z vf06, vf06, vf27y  (was addx.z vf06, vf07, vf07x: sin, for x)
    {0x5CBBFCu, 4u, 0x003B3198u}, // pc 0x1a8 mulx.w vf06, vf06, vf27x  (was addy.w vf06, vf07, vf07y: cos, for y)
    {0x5CBDB4u, 4u, 0x0108DA5Au}, // pc 0x360 the same four for the next sprites
    {0x5CBDBCu, 4u, 0x0088DA5Bu}, // pc 0x368
    {0x5CBDF4u, 4u, 0x005B4219u}, // pc 0x3a0
    {0x5CBE04u, 4u, 0x003B4218u}, // pc 0x3b0
