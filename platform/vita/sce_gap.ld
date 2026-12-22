/* Room after the code segment for the data vita-elf-create appends there
 * ("Cannot allocate N bytes for SCE data at end of segment 0; segment 1
 * overlaps" when the code happened to end close to the data segment's page). */
SECTIONS
{
    . = . + 0x2000;
}
INSERT AFTER .eh_frame;
