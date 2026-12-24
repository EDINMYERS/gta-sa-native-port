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
