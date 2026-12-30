#include <exec/devices.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <common/compiler.h>

#if defined(__INTELLISENSE__)
#include <clib/exec_protos.h>
#include <clib/devicetree_protos.h>
#include <clib/dos_protos.h>
#else
#include <proto/exec.h>
#include <proto/devicetree.h>
#include <proto/dos.h>
#endif

#include "findtoken.h"
#include "wifipi.h"
#include "sdio.h"
#include "mbox.h"
#include "brcm.h"
#include "packet.h"

#ifdef WIFI_QUIET
#define D(x) do { if (0) { x; } } while (0)   /* compiled out, no logging */
#else
#define D(x) x
#endif

struct FirmwareDesc {
    UWORD chipID;
    UWORD chipREVMask;
    CONST_STRPTR binFile;
    CONST_STRPTR clmFile;
    CONST_STRPTR txtFile;
};

struct ModelDesc {
    CONST_STRPTR modelID;
    const struct FirmwareDesc *firmwareTable;
};

const struct FirmwareDesc zero2Desc[] = {
    /* 43430   */ { 43430, 0x0002, (CONST_STRPTR)"brcmfmac43436s-sdio.bin", NULL, (CONST_STRPTR)"brcmfmac43436s-sdio.txt" },
    /* 43430b0 */ { 43430, 0xfffc, (CONST_STRPTR)"brcmfmac43436-sdio.bin", (CONST_STRPTR)"brcmfmac43436-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43436-sdio.txt" },
    /* 43436   */ { 0x0000, 0, (CONST_STRPTR)"brcmfmac43436-sdio.bin", (CONST_STRPTR)"brcmfmac43436-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43436-sdio.txt" },
    /* 43436s  */ { 0x0000, 0, (CONST_STRPTR)"brcmfmac43436s-sdio.bin", NULL, (CONST_STRPTR)"brcmfmac43436s-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

const struct FirmwareDesc model3bDesc[] = {
    /* 43430   */ //{  43430, 0x0002, (CONST_STRPTR)"cyfmac43430-sdio.bin", (CONST_STRPTR)"cyfmac43430-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43430-sdio.txt" },
                  { 43430, 0x0002, (CONST_STRPTR)"brcmfmac43436s-sdio.bin", NULL, (CONST_STRPTR)"brcmfmac43436s-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

const struct FirmwareDesc model3aplusDesc[] = {
    /* 43455   */ { 0x4345, 0x0040, (CONST_STRPTR)"cyfmac43455-sdio.bin", (CONST_STRPTR)"cyfmac43455-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43455-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

const struct FirmwareDesc model3bplusDesc[] = {
    /* 43455   */ { 0x4345, 0x0040, (CONST_STRPTR)"cyfmac43455-sdio.bin", (CONST_STRPTR)"cyfmac43455-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43455-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

const struct FirmwareDesc model4bDesc[] = {
    /* 43455   */ { 0x4345, 0x0040, (CONST_STRPTR)"cyfmac43455-sdio.bin", (CONST_STRPTR)"cyfmac43455-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43455-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

const struct FirmwareDesc modelCM4Desc[] = {
    /* 43455   */ { 0x4345, 0x0040, (CONST_STRPTR)"cyfmac43455-sdio.bin", (CONST_STRPTR)"cyfmac43455-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43455-sdio.txt" },
    /* 43456   */ { 0x4345, 0xffb0, (CONST_STRPTR)"brcmfmac43456-sdio.bin", (CONST_STRPTR)"brcmfmac43456-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43456-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

/* 1.15: Raspberry Pi 5 and Compute Module 5 (BCM2712).  The CM5 datasheet names
 * the CYW43455 only, so ONE row (that of the Pi 4B), not the CM4 table with its
 * 43456 row: another chip revision ends without a match, and RAM:T/wifipi.txt
 * then names the revision.  FindHardware() knows the family by this table. */
const struct FirmwareDesc model5Desc[] = {
    /* 43455   */ { 0x4345, 0x0040, (CONST_STRPTR)"cyfmac43455-sdio.bin", (CONST_STRPTR)"cyfmac43455-sdio.clm_blob", (CONST_STRPTR)"brcmfmac43455-sdio.txt" },
                  { 0x0000, 0, NULL, NULL, NULL }
};

const struct ModelDesc FirmwareMatrix[] = 
{
    { (CONST_STRPTR)"raspberrypi,model-zero-2-w", zero2Desc },
    { (CONST_STRPTR)"raspberrypi,model-zero-w", model3bDesc },   /* BCM43430, same as 3B */
    { (CONST_STRPTR)"raspberrypi,3-model-b", model3bDesc },
    { (CONST_STRPTR)"raspberrypi,3-model-a-plus", model3aplusDesc },
    { (CONST_STRPTR)"raspberrypi,3-model-b-plus", model3bplusDesc },
    { (CONST_STRPTR)"raspberrypi,4-model-b", model4bDesc },
    { (CONST_STRPTR)"raspberrypi,4-compute-module", modelCM4Desc },
    { (CONST_STRPTR)"raspberrypi,5-model-b", model5Desc },
    { (CONST_STRPTR)"raspberrypi,5-compute-module", model5Desc },
    { NULL, NULL }
};

void _bzero(APTR ptr, ULONG sz)
{
    char *p = ptr;
    if (p)
        while(sz--)
            *p++ = 0;
}

APTR _memcpy(APTR dst, CONST_APTR src, ULONG sz)
{
    UBYTE *d = dst;
    const UBYTE *s = src;

    while(sz--) *d++ = *s++;

    return dst;
}

ULONG _strlen(CONST_STRPTR c)
{
    ULONG result = 0;
    while (*c++)
        result++;

    return result;
}

STRPTR _strncpy(STRPTR dst, CONST_STRPTR src, ULONG len)
{
    ULONG slen = _strlen(src);
    if (slen > len)
        slen = len;
    _bzero(dst, len);
    _memcpy(dst, src, slen);
    return dst;
}

STRPTR _strcpy(STRPTR dst, CONST_STRPTR src)
{
    _memcpy(dst, src, _strlen(src) + 1);
    return dst;
}

int _strcmp(CONST_STRPTR s1, CONST_STRPTR s2)
{
	while (*s1 == *s2++)
		if (*s1++ == '\0')
			return (0);
	return (*(const unsigned char *)s1 - *(const unsigned char *)(s2 - 1));
}

int _strncmp(CONST_STRPTR s1, CONST_STRPTR s2, ULONG n)
{
    if (n == 0) {
        return 0;
    }
	while (*s1 == *s2++) {
        if (--n == 0)
            return 0;
		if (*s1++ == '\0')
			return 0;
    }
	return (*(const unsigned char *)s1 - *(const unsigned char *)(s2 - 1));
}

APTR AllocVecPooled(APTR pool, ULONG byteSize)
{
    struct ExecBase *SysBase = *(struct ExecBase **)4UL;
    ULONG *buffer = AllocPooled(pool, byteSize + 8);

    /* Do not continue on failure! */
    if (buffer == NULL)
        return NULL;

    *buffer = byteSize + 8;
    return &buffer[2];
}

APTR AllocVecPooledClear(APTR pool, ULONG byteSize)
{
    struct ExecBase *SysBase = *(struct ExecBase **)4UL;
    ULONG *buffer = AllocPooled(pool, byteSize + 8);
    
    /* Do not continue on failure! */
    if (buffer == NULL)
        return NULL;

    *buffer = byteSize + 8;
    ULONG *clrL = buffer + 2;
    while(byteSize >= 4) { *clrL++ = 0; byteSize -= 4; }
    UBYTE *clrB = (APTR)clrL;
    while(byteSize--) { *clrB++ = 0; }
    return &buffer[2];
}

APTR AllocPooledClear(APTR pool, ULONG byteSize)
{
    struct ExecBase *SysBase = *(struct ExecBase **)4UL;
    ULONG *buffer = AllocPooled(pool, byteSize);

    /* Do not continue on failure! */
    if (buffer == NULL)
        return NULL;

    ULONG *clrL = buffer;
    while(byteSize >= 4) { *clrL++ = 0; byteSize -= 4; }
    UBYTE *clrB = (APTR)clrL;
    while(byteSize--) { *clrB++ = 0; }
    return buffer;
}

void FreeVecPooled(APTR pool, APTR buf)
{
    struct ExecBase *SysBase = *(struct ExecBase **)4UL;
    
    if (!buf) return;

    ULONG *buffer = (APTR)((ULONG)buf - 8);
    ULONG length = *buffer;
    FreePooled(pool, buffer, length);
}

BOOL LoadFirmware(struct Chip *chip)
{
    struct WiFiBase *WiFiBase = chip->c_WiFiBase;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    APTR DeviceTreeBase = WiFiBase->w_DeviceTreeBase;
    struct Library *DOSBase = WiFiBase->w_DosBase;


    BPTR file = Open((CONST_STRPTR)"RAM:T/wifipi.txt", MODE_NEWFILE);
    UBYTE buf[4];
    UWORD data = chip->c_ChipID;
    for (int i=0; i < 4; i++)
    {
        UBYTE b = data & 15;
        if (b < 10) buf[3 - i] = '0' + b;
        else buf[3 - i] = 'a' + b - 10;
        data >>= 4;
    }
    Write(file, buf, 4);
    Write(file, ":", 1);
    data = chip->c_ChipREV;
    for (int i=0; i < 4; i++)
    {
        UBYTE b = data & 15;
        if (b < 10) buf[3 - i] = '0' + b;
        else buf[3 - i] = 'a' + b - 10;
        data >>= 4;
    }
    Write(file, buf, 4);
    Close(file);

    /* Firmware name shall never exceed total size of 256 bytes */
    STRPTR path = AllocVecPooled(WiFiBase->w_MemPool, 256);
    
    D(bug("[WiFi] Trying to match firmware files for chip ID %04lx rev %lx\n", chip->c_ChipID, chip->c_ChipREV));

    /* Proceed if memory allocated */
    if (path != NULL)
    {
        const struct ModelDesc *matrix = FirmwareMatrix;
        CONST_STRPTR model = DT_GetPropValue(DT_FindProperty(DT_OpenKey((CONST_STRPTR)"/"), (CONST_STRPTR)"compatible"));

        /* Go through table of Pi models and find the matching one */
        while (matrix->modelID != NULL)
        {
            /* Check if "compatible" property of root node matches the model */
            if (_strcmp(matrix->modelID, model) == 0)
            {
                /* Yes, break the loop */
                D(bug("[WiFi] Raspberry model match: %s\n", (ULONG)matrix->modelID));
                break;
            }
            else
            {
                /* No, go for next model */
                matrix++;
            }
        }

        if (matrix->firmwareTable != NULL)
        {
            const struct FirmwareDesc *fw = matrix->firmwareTable;

            while(fw->binFile != NULL)
            {
                if (fw->chipID == chip->c_ChipID && (fw->chipREVMask & (1 << chip->c_ChipREV)) != 0)
                {
                    /* We have match. Begin with .bin file as this is the largest one */
                    BPTR file; 
                    LONG size;
                    UBYTE *buffer;
                    ULONG allocSize;
                    ULONG dst_pos, src_pos;

                    D(bug("[WiFi] ChipID match\n"));

                    /* Reset path */
                    AddPart(path, (CONST_STRPTR)"DEVS:Firmware", 255);
                    /* Add bin file to the path */
                    AddPart(path, fw->binFile, 255);

                    file = Open(path, MODE_OLDFILE);
                    if (file == 0)
                    {
                        D(bug("[WiFi] Error opening firmware BIN file\n"));
                        return FALSE;
                    }
                    Seek(file, 0, OFFSET_END);
                    size = Seek(file, 0, OFFSET_BEGINING);

                    D(bug("[WiFi] Firmware %s file size: %ld bytes\n", (ULONG)fw->binFile, size));
                    allocSize = size;
                    buffer = AllocVecPooled(WiFiBase->w_MemPool, allocSize);
                    if (buffer == NULL)
                    {
                        Close(file);
                        D(bug("[WiFi] Error allocating memory\n"));
                        return FALSE;
                    }
                    if (Read(file, buffer, size) != size)
                    {
                        D(bug("[WiFi] Something went wrong when reading WiFi firmware\n"));
                        Close(file);
                        FreeVecPooled(WiFiBase->w_MemPool, buffer);
                        return FALSE;
                    }
                    Close(file);

                    /* Upload firmware to the WiFi module */

                    chip->c_FirmwareBase = AllocPooled(WiFiBase->w_MemPool, size);
                    CopyMem(buffer, chip->c_FirmwareBase, size);
                    chip->c_FirmwareSize = size;

                    /* If clm_blob file exists, load it */
                    if (fw->clmFile != NULL)
                    {
                        /* Reset path */
                        AddPart(path, (CONST_STRPTR)"DEVS:Firmware", 255);
                        /* Add bin file to the path */
                        AddPart(path, fw->clmFile, 255);

                        file = Open(path, MODE_OLDFILE);
                        if (file == 0)
                        {
                            D(bug("[WiFi] Error opening firmware CLM file\n"));
                            return FALSE;
                        }
                        Seek(file, 0, OFFSET_END);
                        size = Seek(file, 0, OFFSET_BEGINING);

                        D(bug("[WiFi] Firmware %s file size: %ld bytes\n", (ULONG)fw->clmFile, size));
                        if ((ULONG)size > allocSize)
                        {
                            FreeVecPooled(WiFiBase->w_MemPool, buffer);
                            allocSize = size;
                            buffer = AllocVecPooled(WiFiBase->w_MemPool, size);
                        }
                        
                        if (buffer == NULL)
                        {
                            Close(file);
                            D(bug("[WiFi] Error allocating memory\n"));
                            return FALSE;
                        }
                        if (Read(file, buffer, size) != size)
                        {
                            D(bug("[WiFi] Something went wrong when reading WiFi firmware\n"));
                            Close(file);
                            FreeVecPooled(WiFiBase->w_MemPool, buffer);
                            return FALSE;
                        }
                        Close(file);

                        /* Upload firmware to the WiFi module */

                        chip->c_CLMBase = AllocPooled(WiFiBase->w_MemPool, size);
                        CopyMem(buffer, chip->c_CLMBase, size);
                        chip->c_CLMSize = size;
                    }

                    /* Load NVRAM file */
                    /* Reset path */
                    AddPart(path, (CONST_STRPTR)"DEVS:Firmware", 255);
                    /* Add bin file to the path */
                    AddPart(path, fw->txtFile, 255);

                    file = Open(path, MODE_OLDFILE);
                    if (file == 0)
                    {
                        D(bug("[WiFi] Error opening firmware TXT file\n"));
                        return FALSE;
                    }
                    Seek(file, 0, OFFSET_END);
                    size = Seek(file, 0, OFFSET_BEGINING);

                    D(bug("[WiFi] Firmware %s file size: %ld bytes\n", (ULONG)fw->txtFile, size));
                    if ((ULONG)size > allocSize)
                    {
                        FreeVecPooled(WiFiBase->w_MemPool, buffer);
                        allocSize = size;
                        buffer = AllocVecPooled(WiFiBase->w_MemPool, size);
                    }
                    
                    if (buffer == NULL)
                    {
                        Close(file);
                        D(bug("[WiFi] Error allocating memory\n"));
                        return FALSE;
                    }
                    if (Read(file, buffer, size) != size)
                    {
                        D(bug("[WiFi] Something went wrong when reading WiFi firmware\n"));
                        Close(file);
                        FreeVecPooled(WiFiBase->w_MemPool, buffer);
                        return FALSE;
                    }
                    Close(file);

                    /* 
                        Parse and reformat NVRAM file. It can be done in place since the resulting NVRAM
                        will be shorter (by comments) or same size (if no commends or whitespace were used)
                    */
                    src_pos = dst_pos = 0;

                    do
                    {
                        // Remove whitespace and newlines at beginning of the line
                        while(src_pos < (ULONG)size && (buffer[src_pos] == ' ' || buffer[src_pos] == '\t' || buffer[src_pos] == '\n'))
                        {
                            src_pos++;
                            continue;
                        }
                        
                        // If line begins with '#' then it is a comment, remove until end of line
                        if (buffer[src_pos] == '#')
                        {
                            while(buffer[src_pos] != 10 && src_pos < (ULONG)size) {
                                src_pos++;
                            }

                            // Skip new line
                            src_pos++;
                            continue;
                        }
                        
                        // Now there is a token, copy it until newline character
                        while(src_pos < (ULONG)size && buffer[src_pos] != '\n')
                            buffer[dst_pos++] = buffer[src_pos++];
                        
                        // Skip new line
                        src_pos++;
                        
                        // Go back to remove trailing whitespace
                        while(buffer[--dst_pos] == ' ');

                        dst_pos++;

                        // Apply 0 at the end of the entry
                        buffer[dst_pos++] = 0;

                    } while(src_pos < (ULONG)size);

                    // put extra 0 at end of config
                    buffer[dst_pos++] = 0x00;

                    // Pad to 4 byte boundary
                    while (dst_pos & 3) buffer[dst_pos++] = 0x00;

                    // Get number of words and convert it to a checksum
                    ULONG words = dst_pos / 4;
                    words = (words & 0xFFFF) | (~words << 16);

                    // Add checksum at end of NVRAM
                    buffer[dst_pos++] = words & 0xff;
                    buffer[dst_pos++] = (words >> 8) & 0xff;
                    buffer[dst_pos++] = (words >> 16) & 0xff;
                    buffer[dst_pos++] = (words >> 24) & 0xff;

                    /* Upload NVRAM to WiFi module */
                    
                    chip->c_ConfigBase = AllocPooled(WiFiBase->w_MemPool, dst_pos);
                    CopyMem(buffer, chip->c_ConfigBase, dst_pos);
                    chip->c_ConfigSize = dst_pos;

                    /* Get rid of temporary buffer */
                    FreeVecPooled(WiFiBase->w_MemPool, buffer);
                    FreeVecPooled(WiFiBase->w_MemPool, path);
                    
                    return TRUE;
                }
                else
                {
                    fw++;
                }
            }
        }
    }

    FreeVecPooled(WiFiBase->w_MemPool, path);

    return FALSE;
}
/* TRUE for characters that terminate a key_mgmt token value. */
static int is_value_delim(UBYTE c)
{
    return (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '}');
}

/* Load ENV:SYS/Wireless.prefs (wpa_supplicant style) into w_NetworkConfigVar
 * and parse it into w_NetworkConfig (SSID/PSK/key_mgmt/country).  Shared by the
 * SANA-II device (StartUnit) and the MNI driver (wm_chip_init); the MNI bypasses
 * the unit task where this used to live.  Needs w_DosBase + w_MemPool (set by
 * WiFi_Init).  Prototype: packet.h. */
void wifi_load_prefs(struct WiFiBase *WiFiBase)
{
    struct ExecBase *SysBase = WiFiBase->w_SysBase;

    /* Widest 5 GHz channel (1.10, 02.11.2026): 20 MHz unless ENV:CAOSwifi/Width5G
     * says 40 or 80.  Measured on a PiStorm CM4 and a Pi 3A+ (5 GHz ch 36-48,
     * 80 MHz AP): the Amiga's upload fell to 0.4-1.8 MB/s for hours at 80 MHz
     * and to 0.8 MB/s at 40 MHz on the Pi 3A+, while 20 MHz gave 2.7 MB/s on
     * both; downloads were not hit.  A separate variable, not a Wireless.prefs
     * key: ParseConfig stops at a key it does not know, so older drivers and
     * other readers of that file would break on a new one. */
    WiFiBase->w_Width5G = 20;
    WiFiBase->w_Width5GFromEnv = 0;

    if (WiFiBase->w_DosBase)
    {
        struct Library *DOSBase = (struct Library *)WiFiBase->w_DosBase;
        UBYTE buffer[4];

        {
            UBYTE wbuf[8];
            LONG wlen = GetVar((CONST_STRPTR)"CAOSwifi/Width5G", wbuf, sizeof(wbuf), GVF_GLOBAL_ONLY);

            /* exactly "20", "40" or "80" (GetVar stops at a line feed and
             * terminates; trailing blanks/CR from an edited file are fine) */
            if (wlen >= 2 && wlen < (LONG)sizeof(wbuf) &&
                (wbuf[2] == 0 || wbuf[2] == ' ' || wbuf[2] == '\t' || wbuf[2] == '\r'))
            {
                UBYTE w = 0;
                if (wbuf[0] == '2' && wbuf[1] == '0') w = 20;
                else if (wbuf[0] == '4' && wbuf[1] == '0') w = 40;
                else if (wbuf[0] == '8' && wbuf[1] == '0') w = 80;
                if (w != 0)
                {
                    WiFiBase->w_Width5G = w;
                    WiFiBase->w_Width5GFromEnv = 1;
                }
            }
        }

        /* GVF_BINARY_VAR: GetVar returns the full length via IoErr() when the
         * supplied buffer is too small. */
        if (GetVar((CONST_STRPTR)"SYS/Wireless.prefs", buffer, 4, GVF_BINARY_VAR) > 0)
        {
            ULONG requiredLength = IoErr();
            UBYTE *config = AllocPooled(WiFiBase->w_MemPool, requiredLength + 1);
            if (config != NULL)
            {
                GetVar((CONST_STRPTR)"SYS/Wireless.prefs", config,
                       requiredLength + 1, GVF_BINARY_VAR);
                config[requiredLength] = 0;     /* terminate for the parser */
                WiFiBase->w_NetworkConfigVar = config;
                WiFiBase->w_NetworkConfigLength = requiredLength;
                ParseConfig(WiFiBase);
            }
        }
        else
        {
            D(bug("[WiFi] No SYS/Wireless.prefs found\n"));
        }
    }
}

void ParseConfig(struct WiFiBase *WiFiBase)
{
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    UBYTE *config = WiFiBase->w_NetworkConfigVar;
    LONG remaining = WiFiBase->w_NetworkConfigLength;
    ULONG len;
    enum {
        S_WAITING_FOR_START,
        S_WAITING_FOR_KEY,
        S_SSID,
        S_KEY_MGMT,
        S_PSK,
        S_COUNTRY,
        S_DONE,
        S_ERROR,
    } state = S_WAITING_FOR_START;
    D(bug("[WiFi] ParseConfig\n"));

    while (remaining > 0 && state != S_DONE && state != S_ERROR)
    {
        // Skip empty lines and whitespace, but only if waiting for key or start
        if ((state == S_WAITING_FOR_KEY || state == S_WAITING_FOR_START) &&
            (*config == '\n' || *config == '\r' || *config == ' ' || *config == '\t'))
        {
            config++;
            remaining--;
        }
        // Skip '#' comment lines (wpa_supplicant.conf style) between tokens
        else if ((state == S_WAITING_FOR_KEY || state == S_WAITING_FOR_START) &&
                 *config == '#')
        {
            while (remaining > 0 && *config != '\n' && *config != '\r')
            {
                config++;
                remaining--;
            }
        }
        else
        {
            switch (state)
            {
                case S_WAITING_FOR_START:
                    if (_strncmp((CONST_STRPTR)"network={", config, 9) == 0)
                    {
                        state = S_WAITING_FOR_KEY;
                        config += 9;
                        remaining -= 9;
                    }
                    else if (_strncmp((CONST_STRPTR)"country=", config, 8) == 0)
                    {
                        config += 8;
                        remaining -= 8;
                        state = S_COUNTRY;
                    }
                    else
                    {
                        /* Unknown top-level token: bail out rather than spin
                         * forever on the same character. */
                        bug("[WiFi] Unexpected token at top level\n");
                        state = S_ERROR;
                    }
                    break;
                
                case S_WAITING_FOR_KEY:
                    if (*config == '}')
                    {
                        state = S_DONE;
                    }
                    else if (_strncmp((CONST_STRPTR)"ssid=\"", config, 6) == 0)
                    {
                        config += 6;
                        remaining -= 6;
                        state = S_SSID;
                    }
                    else if (_strncmp((CONST_STRPTR)"psk=", config, 4) == 0)
                    {
                        config += 4;
                        remaining -= 4;
                        state = S_PSK;
                    }
                    else if (_strncmp((CONST_STRPTR)"key_mgmt=", config, 9) == 0)
                    {
                        config += 9;
                        remaining -= 9;
                        state = S_KEY_MGMT;
                    }
                    else
                    {
                        bug("[WiFi] Unknown character found: %ld\n", *config);
                        state = S_ERROR;
                    }
                    break;
                
                case S_SSID:
                    // Get length of SSID. Break with error if \n, \r or \t is found
                    for (len=0; config[len] != '"'; len++)
                    {
                        if (config[len] == '\n' || config[len] == '\r' || config[len] == '\t')
                        {
                            bug("[WiFi] Illegal character found in SSID\n");
                            state = S_ERROR;
                            break;
                        }
                    }
                    WiFiBase->w_NetworkConfig.nc_SSID = AllocVecPooled(WiFiBase->w_MemPool, len + 1);
                    CopyMem(config, WiFiBase->w_NetworkConfig.nc_SSID, len);
                    WiFiBase->w_NetworkConfig.nc_SSID[len] = 0;
                    state = S_WAITING_FOR_KEY;
                    config += len + 1;
                    remaining -= len + 1;
                    break;
                
                case S_PSK:
                {
                    /* psk= is either a quoted ASCII passphrase (psk="...") or an
                     * unquoted 64-hex-digit pre-shared key (psk=0123..). */
                    UBYTE quoted = (remaining > 0 && *config == '"');
                    if (quoted)
                    {
                        config++;
                        remaining--;
                    }
                    for (len = 0; (LONG)len < remaining; len++)
                    {
                        UBYTE ch = config[len];
                        if (quoted)
                        {
                            if (ch == '"')
                                break;
                            if (ch == '\n' || ch == '\r' || ch == '\t')
                            {
                                bug("[WiFi] Illegal character found in PSK\n");
                                state = S_ERROR;
                                break;
                            }
                        }
                        else
                        {
                            /* unquoted value ends at whitespace or '}' */
                            if (ch == '\n' || ch == '\r' || ch == '\t' ||
                                ch == ' ' || ch == '}')
                                break;
                        }
                    }
                    if (state == S_ERROR)
                        break;
                    WiFiBase->w_NetworkConfig.nc_PSK = AllocVecPooled(WiFiBase->w_MemPool, len + 1);
                    CopyMem(config, WiFiBase->w_NetworkConfig.nc_PSK, len);
                    WiFiBase->w_NetworkConfig.nc_PSK[len] = 0;
                    state = S_WAITING_FOR_KEY;
                    config += len + (quoted ? 1 : 0);   /* skip closing quote */
                    remaining -= len + (quoted ? 1 : 0);
                    break;
                }
                
                case S_KEY_MGMT:
                    if (_strncmp((CONST_STRPTR)"NONE", config, 4) == 0 && is_value_delim(config[4]))
                    {
                        WiFiBase->w_NetworkConfig.nc_Open = TRUE;
                        WiFiBase->w_NetworkConfig.nc_KeyMgmt = NC_KEYMGMT_NONE;
                    }
                    else if (_strncmp((CONST_STRPTR)"WPA2-PSK", config, 8) == 0 && is_value_delim(config[8]))
                    {
                        WiFiBase->w_NetworkConfig.nc_KeyMgmt = NC_KEYMGMT_WPA_PSK;
                    }
                    else if (_strncmp((CONST_STRPTR)"WPA-PSK", config, 7) == 0 && is_value_delim(config[7]))
                    {
                        WiFiBase->w_NetworkConfig.nc_KeyMgmt = NC_KEYMGMT_WPA_PSK;
                    }
                    else if (_strncmp((CONST_STRPTR)"SAE", config, 3) == 0 && is_value_delim(config[3]))
                    {
                        WiFiBase->w_NetworkConfig.nc_KeyMgmt = NC_KEYMGMT_SAE;
                    }
                    else
                    {
                        bug("[WiFi] Error parsing key_mgmt\n");
                        state = S_ERROR;
                        break;
                    }
                    /* Consume the rest of the value so space-separated lists
                     * like "WPA-PSK WPA2-PSK" don't trip S_WAITING_FOR_KEY. */
                    while (remaining > 0 && *config != '\n' &&
                           *config != '\r' && *config != '}')
                    {
                        config++;
                        remaining--;
                    }
                    state = S_WAITING_FOR_KEY;
                    break;

                case S_COUNTRY:
                {
                    ULONG i = 0;
                    /* Copy the ISO country code up to the next delimiter. */
                    while (i < sizeof(WiFiBase->w_NetworkConfig.nc_Country) - 1 &&
                           remaining > 0 &&
                           *config != ' ' && *config != '\t' &&
                           *config != '\n' && *config != '\r')
                    {
                        WiFiBase->w_NetworkConfig.nc_Country[i++] = *config;
                        config++;
                        remaining--;
                    }
                    WiFiBase->w_NetworkConfig.nc_Country[i] = 0;
#ifdef WIFI_TEST_NO_COUNTRY
                    /* TEST build only (build.py --no-country): as if the prefs file
                     * named no country - no "country" is sent to the firmware, in
                     * ensure_radio_up and in the connect path alike. */
                    WiFiBase->w_NetworkConfig.nc_Country[0] = 0;
#endif
                    /* Discard any over-long remainder of the code. */
                    while (remaining > 0 &&
                           *config != ' ' && *config != '\t' &&
                           *config != '\n' && *config != '\r')
                    {
                        config++;
                        remaining--;
                    }
                    state = S_WAITING_FOR_START;
                    break;
                }

                default:        /* S_DONE / S_ERROR: handled by loop guard */
                    break;
            }
        }
    }

    /* wpa_supplicant default: a PSK with no explicit key_mgmt means WPA-PSK.
     * Applied before the summary below so the log shows the effective value. */
    if (state == S_DONE &&
        WiFiBase->w_NetworkConfig.nc_PSK &&
        !WiFiBase->w_NetworkConfig.nc_Open &&
        WiFiBase->w_NetworkConfig.nc_KeyMgmt == NC_KEYMGMT_NONE)
    {
        WiFiBase->w_NetworkConfig.nc_KeyMgmt = NC_KEYMGMT_WPA_PSK;
    }

    if (state != S_DONE && state != S_ERROR)
    {
        D(bug("[WiFi] Config parsing ended with illegal state %ld\n", state));
    }
    else
    {
        D(bug("[WiFi] Parse OK. Configured network:\n"));
        if (WiFiBase->w_NetworkConfig.nc_SSID)
        {
            D(bug("[WiFi]   SSID='%s'\n", (ULONG)WiFiBase->w_NetworkConfig.nc_SSID));
        }
        if (WiFiBase->w_NetworkConfig.nc_PSK)
        {
            D(bug("[WiFi]   PSK='%s'\n", (ULONG)WiFiBase->w_NetworkConfig.nc_PSK));
        }
        D(bug("[WiFi]   Open network=%s\n", (ULONG)(WiFiBase->w_NetworkConfig.nc_Open ? "YES" : "NO")));
        D(bug("[WiFi]   key_mgmt=%ld country='%s'\n",
            (ULONG)WiFiBase->w_NetworkConfig.nc_KeyMgmt,
            (ULONG)WiFiBase->w_NetworkConfig.nc_Country));
    }
}
/*
    Some properties, like e.g. #size-cells, are not always available in a key, but in that case the properties
    should be searched for in the parent. The process repeats recursively until either root key is found
    or the property is found, whichever occurs first
*/
CONST_APTR GetPropValueRecursive(APTR key, CONST_STRPTR property, APTR DeviceTreeBase)
{
    do {
        /* Find the property first */
        APTR prop = DT_FindProperty(key, property);

        if (prop)
        {
            /* If property is found, get its value and exit */
            return DT_GetPropValue(prop);
        }
        
        /* Property was not found, go to the parent and repeat */
        key = DT_GetParent(key);
    } while (key);

    return NULL;
}

/*
    1.14: the entry of the model table for the board the driver runs on, NULL for
    a board it was not written for.  Same test as the firmware match below: the
    first string of the root node's "compatible".  Reads the device tree only.
*/
static const struct ModelDesc *KnownBoard(APTR DeviceTreeBase)
{
    APTR root = DT_OpenKey((CONST_STRPTR)"/");
    APTR prop = root ? DT_FindProperty(root, (CONST_STRPTR)"compatible") : NULL;
    CONST_STRPTR model = prop ? DT_GetPropValue(prop) : NULL;
    const struct ModelDesc *matrix;

    /* the value stays valid after the close: it lies in the tree (1.13 used it the same way) */
    if (root != NULL)
        DT_CloseKey(root);

    if (model == NULL)
        return NULL;

    for (matrix = FirmwareMatrix; matrix->modelID != NULL; matrix++)
    {
        if (_strcmp(matrix->modelID, model) == 0)
            return matrix;
    }

    return NULL;
}

/*
    1.14: the "reg" base of the node that /aliases/<alias> names, as 1.13 read it
    (cell address_cells - 1), but only when the alias, its node and a "reg" long
    enough are really there.  Returns 0 and leaves *base alone otherwise.
    Reads the device tree only.
*/
static int AliasRegBase(CONST_STRPTR alias, ULONG *base, APTR DeviceTreeBase)
{
    APTR key = DT_OpenKey((CONST_STRPTR)"/aliases");
    CONST_STRPTR path;
    const ULONG *addr;
    const ULONG *reg = NULL;
    APTR prop;
    ULONG address_cells = 1;

    if (key == NULL)
        return 0;

    prop = DT_FindProperty(key, alias);
    path = prop ? DT_GetPropValue(prop) : NULL;
    DT_CloseKey(key);
    if (path == NULL)
        return 0;

    key = DT_OpenKey(path);
    if (key == NULL)
        return 0;

    addr = GetPropValueRecursive(key, (CONST_STRPTR)"#address-cells", DeviceTreeBase);
    if (addr != NULL)
        address_cells = *addr;

    prop = DT_FindProperty(key, (CONST_STRPTR)"reg");
    if (prop != NULL && address_cells >= 1 && address_cells <= 4 && DT_GetPropLen(prop) >= 4 * address_cells)
        reg = DT_GetPropValue(prop);

    DT_CloseKey(key);
    if (reg == NULL)
        return 0;

    *base = reg[address_cells - 1];
    return 1;
}

/*
    1.14: decide from the device tree alone whether this is a board the driver
    knows and where its mailbox, SDIO host and GPIO block are.  Up to 1.13 the
    init took whatever the three aliases gave, also nothing, and went on to
    write the GPIO function registers, call the mailbox (two poll loops with no
    timeout) and wait on the system timer.  On a Raspberry Pi Compute Module 5
    (BCM2712: no "mmc" and no "gpio" alias, another GPIO block, another SDIO
    host) that meant writes to addresses the tree never named, inside the
    OpenDevice() the network start waits for (21.12.2026, one start that did
    not reach Workbench; cause not proven).
    Returns 1 with w_MailBox, w_SDIOBase and w_GPIOBase set exactly as 1.13 set
    them on a Pi 3 / Pi 4 / CM4 / Zero; returns 0 with all three NULL and
    without a single hardware access otherwise.  The caller then leaves w_Unit
    NULL and WiFi_Open() refuses the open (IOERR_OPENFAIL).
*/
/* 1.15: a property of a node as whole 32-bit cells (big-endian, as the 68k is).
 * Returns the cell count; 0 = no node, no property, no value, or not whole cells.
 * The value stays valid after the close: it lies in the tree. */
static ULONG TreeCells(CONST_STRPTR node, CONST_STRPTR name, const ULONG **value, APTR DeviceTreeBase)
{
    APTR key = DT_OpenKey(node);
    APTR prop;
    ULONG len = 0;

    *value = NULL;
    if (key == NULL)
        return 0;
    prop = DT_FindProperty(key, name);
    if (prop != NULL)
    {
        len = DT_GetPropLen(prop);
        *value = DT_GetPropValue(prop);
    }
    DT_CloseKey(key);
    if (*value == NULL || len == 0 || (len & 3) != 0)
    {
        *value = NULL;
        return 0;
    }
    return len / 4;
}

/* 1.15: Raspberry Pi 5 / Compute Module 5 under the Emu68 BCM2712 kernel.
 * The peripherals lie above 4 GB (SDIO2 at 0x10_01100000, the system timer at
 * 0x10_7c003000); the kernel maps windows into the 32-bit space and says where
 * in nodes it builds itself.  The addresses differ between kernel builds
 * (SDIO2: 0xf2300000 in Emu68 PR 359, 0xf7100000 in the 0.2.5 beta kernel), so
 * they are taken from the tree and from nowhere else:
 *   /emu68/bcm2712-sdio2  "reg" = { m68k address, size }, "clock-hz" = base clock
 *   /emu68/bcm2712-mmio   "soc-vc7" = { physical high, physical low, m68k address, size }
 * The kernel has also set the pin functions and switched WL_ON on before any
 * driver runs.  Nothing of the Pi 3/4 lookup (the aliases mailbox, mmc, gpio;
 * on this board "mmc0" is the SD card's host) is used, and the mailbox and
 * GPIO bases stay NULL.  Reads the tree only. */
#define BCM2712_PHYS_HIGH       0x10UL
#define BCM2712_SYSTIMER_CLO    0x7c003004UL    /* low word of the physical address of CLO */
static int FindHardware2712(struct WiFiBase *WiFiBase, APTR DeviceTreeBase)
{
    struct ExecBase *SysBase = WiFiBase->w_SysBase;     /* for bug() in the debug builds */
    const ULONG *reg, *clk, *vc7;
    ULONG off;

    (void)SysBase;

    if (TreeCells((CONST_STRPTR)"/emu68/bcm2712-sdio2", (CONST_STRPTR)"reg", &reg, DeviceTreeBase) != 2 ||
        reg[0] == 0 || reg[1] < SDIO2_CFG_SIZE || reg[0] + SDIO2_CFG_SIZE < reg[0])
    {
        D(bug("[WiFi] BCM2712: no usable /emu68/bcm2712-sdio2 reg: no hardware access\n"));
        return 0;
    }
    if (TreeCells((CONST_STRPTR)"/emu68/bcm2712-sdio2", (CONST_STRPTR)"clock-hz", &clk, DeviceTreeBase) != 1 ||
        clk[0] < 25000000UL || clk[0] > 400000000UL)
    {
        D(bug("[WiFi] BCM2712: no usable /emu68/bcm2712-sdio2 clock-hz: no hardware access\n"));
        return 0;
    }
    if (TreeCells((CONST_STRPTR)"/emu68/bcm2712-mmio", (CONST_STRPTR)"soc-vc7", &vc7, DeviceTreeBase) != 4 ||
        vc7[0] != BCM2712_PHYS_HIGH || BCM2712_SYSTIMER_CLO < vc7[1])
    {
        D(bug("[WiFi] BCM2712: no usable /emu68/bcm2712-mmio soc-vc7: no hardware access\n"));
        return 0;
    }
    off = BCM2712_SYSTIMER_CLO - vc7[1];
    if (vc7[3] < 4 || off > vc7[3] - 4 || vc7[2] + off < vc7[2])
    {
        D(bug("[WiFi] BCM2712: the soc-vc7 window does not cover the system timer: no hardware access\n"));
        return 0;
    }

    WiFiBase->w_SDIOBase = (APTR)reg[0];
    WiFiBase->w_SDIOClock = clk[0];
    WiFiBase->w_TimerCLO = (volatile ULONG *)(vc7[2] + off);
    WiFiBase->w_IsBCM2712 = 1;

    D(bug("[WiFi] BCM2712: SDIO2 at %08lx, base clock %ld Hz, timer CLO at %08lx\n",
          (ULONG)WiFiBase->w_SDIOBase, WiFiBase->w_SDIOClock, (ULONG)WiFiBase->w_TimerCLO));
    return 1;
}

static int FindHardware(struct WiFiBase *WiFiBase, APTR DeviceTreeBase)
{
    const struct ModelDesc *model;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    ULONG mbox = 0, mmc = 0, gpio = 0;
    ULONG address_cells = 1;
    ULONG cpu_address_cells = 1;
    const ULONG *addr;
    const ULONG *cpu_addr;
    const ULONG *reg = NULL;
    APTR key;
    APTR root;
    APTR prop;

    (void)SysBase;

    model = KnownBoard(DeviceTreeBase);
    if (model == NULL)
    {
        D(bug("[WiFi] Not a board this driver knows: no hardware access, the device will not open\n"));
        return 0;
    }

    /* 1.15: the Pi 5 family has its own lookup; nothing below is for it */
    if (model->firmwareTable == model5Desc)
        return FindHardware2712(WiFiBase, DeviceTreeBase);

    /* VC4 physical addresses of the mailbox, the EMMC (SDIO) host and the GPIO block */
    if (!AliasRegBase((CONST_STRPTR)"mailbox", &mbox, DeviceTreeBase) ||
        !AliasRegBase((CONST_STRPTR)"mmc", &mmc, DeviceTreeBase) ||
        !AliasRegBase((CONST_STRPTR)"gpio", &gpio, DeviceTreeBase))
    {
        D(bug("[WiFi] Device tree without a mailbox, mmc or gpio alias: no hardware access\n"));
        return 0;
    }

    /* Open /soc key and learn about VC4 to CPU mapping. Use it to adjust the addresses obtained above */
    key = DT_OpenKey((CONST_STRPTR)"/soc");
    root = DT_OpenKey((CONST_STRPTR)"/");
    if (key == NULL || root == NULL)
    {
        if (key != NULL)
            DT_CloseKey(key);
        if (root != NULL)
            DT_CloseKey(root);
        D(bug("[WiFi] Device tree without /soc: no hardware access\n"));
        return 0;
    }

    addr = GetPropValueRecursive(key, (CONST_STRPTR)"#address-cells", DeviceTreeBase);
    prop = DT_FindProperty(root, (CONST_STRPTR)"#address-cells");
    cpu_addr = prop ? DT_GetPropValue(prop) : NULL;

    if (addr != NULL)
        address_cells = *addr;

    if (cpu_addr != NULL)
        cpu_address_cells = *cpu_addr;

    prop = DT_FindProperty(key, (CONST_STRPTR)"ranges");
    if (prop != NULL && address_cells >= 1 && address_cells <= 4 && cpu_address_cells >= 1 && cpu_address_cells <= 4 &&
        DT_GetPropLen(prop) >= 4 * (address_cells + cpu_address_cells))
        reg = DT_GetPropValue(prop);

    /* the values stay valid after the close: they lie in the tree (1.13 used them the same way) */
    DT_CloseKey(key);
    DT_CloseKey(root);

    if (reg == NULL)
    {
        D(bug("[WiFi] Device tree /soc without usable ranges: no hardware access\n"));
        return 0;
    }

    {
        ULONG phys_vc4 = reg[address_cells - 1];
        ULONG phys_cpu = reg[address_cells + cpu_address_cells - 1];

        WiFiBase->w_MailBox = (APTR)(mbox - phys_vc4 + phys_cpu);
        WiFiBase->w_SDIOBase = (APTR)(mmc - phys_vc4 + phys_cpu);
        WiFiBase->w_GPIOBase = (APTR)(gpio - phys_vc4 + phys_cpu);
        /* 1.15: the clock all waits use.  On a Pi 3/4 the address every earlier
         * version had as a constant in sixteen places. */
        WiFiBase->w_TimerCLO = (volatile ULONG *)0xf2003004;
        WiFiBase->w_IsBCM2712 = 0;
    }

    D(bug("[WiFi]   Mailbox at %08lx\n", (ULONG)WiFiBase->w_MailBox));
    D(bug("[WiFi]   SDIO regs at %08lx\n", (ULONG)WiFiBase->w_SDIOBase));
    D(bug("[WiFi]   GPIO regs at %08lx\n", (ULONG)WiFiBase->w_GPIOBase));

    return 1;
}

/* 1.15: does the driver's clock advance?  Reads only. */
static int ClockCounts(struct WiFiBase *WiFiBase)
{
    ULONG first = WiFi_Now(WiFiBase);
    ULONG n;

    for (n = 0; n < 100000; n++)
    {
        if (WiFi_Now(WiFiBase) != first)
            return 1;
    }
    return 0;
}

/* 1.15: one line of text into RAM:T/wifipi.txt, the file LoadFirmware() writes
 * the chip id to - for an init that ends before it gets there.  Needs dos.library
 * (a Process); silently nothing otherwise. */
static void InitNote(struct WiFiBase *WiFiBase, CONST_STRPTR text)
{
    struct Library *DOSBase = WiFiBase->w_DosBase;
    BPTR file;
    ULONG len = 0;

    if (DOSBase == NULL)
        return;
    while (text[len] != 0)
        len++;
    file = Open((CONST_STRPTR)"RAM:T/wifipi.txt", MODE_NEWFILE);
    if (file != 0)
    {
        Write(file, (APTR)text, len);
        Close(file);
    }
}

/* 1.15, BCM2712 only: the note of a host start that ended early - the step
 * sdio_init() was in and the host's registers as they stand then (reads only),
 * so that "the bus power did not stay on", "no card seen" and "no answer to
 * CMD5" can be told apart without a trace build.  The buffer comes from the
 * pool: the caller's stack is ramlib's. */
static STRPTR NoteHex(STRPTR p, CONST_STRPTR name, ULONG v)
{
    int i;

    while (*name != 0)
        *p++ = *name++;
    for (i = 28; i >= 0; i -= 4)
    {
        UBYTE d = (v >> i) & 15;
        *p++ = (d < 10) ? ('0' + d) : ('a' + d - 10);
    }
    return p;
}

static void InitNote2712(struct WiFiBase *WiFiBase)
{
    static const char * const stepName[] = {
        "before the host reset", "host reset", "card present", "internal clock", "CMD0", "CMD8",
        "CMD5 (is it an SDIO card)", "CMD5 (voltage)", "clock switch", "CMD3"
    };
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    APTR host = WiFiBase->w_SDIOBase;
    UBYTE step = WiFiBase->w_InitStep;
    ULONG status, ctl0, ctl1;
    CONST_STRPTR t;
    STRPTR buf, p;

    (void)SysBase;

    buf = AllocPooled(WiFiBase->w_MemPool, 512);
    if (buf == NULL)
        return;
    p = buf;
    for (t = (CONST_STRPTR)"CAOSwifi on a BCM2712: the host start ended at step "; *t != 0; ) *p++ = *t++;
    if (step <= SDIO_STEP_CMD3)
    {
        *p++ = '0' + step;
        *p++ = ' ';
        t = (CONST_STRPTR)stepName[step];
    }
    else
        t = (CONST_STRPTR)"? (a step this text does not know)";
    while (*t != 0)
        *p++ = *t++;
    status = rd32(host, EMMC_STATUS);
    ctl0 = rd32(host, EMMC_CONTROL0);
    ctl1 = rd32(host, EMMC_CONTROL1);
    p = NoteHex(p, (CONST_STRPTR)"\nstatus ", status);
    p = NoteHex(p, (CONST_STRPTR)" control0 ", ctl0);
    p = NoteHex(p, (CONST_STRPTR)" control1 ", ctl1);
    p = NoteHex(p, (CONST_STRPTR)" interrupt ", rd32(host, EMMC_INTERRUPT));
    p = NoteHex(p, (CONST_STRPTR)"\ncfg ", rd32(host, SDIO2_CFG_CTRL));
    p = NoteHex(p, (CONST_STRPTR)" pinsel ", rd32(host, SDIO2_CFG_SD_PIN_SEL));
    p = NoteHex(p, (CONST_STRPTR)" cq ", rd32(host, SDIO2_CFG_CQ_CAPABILITY));
    /* the three bits that matter, in words, at every step (a bus power that
     * did not stay on ends at CMD5 when "card present" is forced) */
    for (t = (CONST_STRPTR)"\nbus power (control0 bit 8): "; *t != 0; ) *p++ = *t++;
    for (t = (CONST_STRPTR)((ctl0 & 0x100) ? "on" : "OFF"); *t != 0; ) *p++ = *t++;
    for (t = (CONST_STRPTR)". card clock (control1 bit 2): "; *t != 0; ) *p++ = *t++;
    for (t = (CONST_STRPTR)((ctl1 & 0x4) ? "on" : "off"); *t != 0; ) *p++ = *t++;
    for (t = (CONST_STRPTR)". card present (status bit 16): "; *t != 0; ) *p++ = *t++;
    for (t = (CONST_STRPTR)((status & 0x10000) ? "yes" : "NO"); *t != 0; ) *p++ = *t++;
    if (step == SDIO_STEP_CMD5)
        t = (CONST_STRPTR)".\nNo answer to CMD5. If the bus power is on: no wireless module on this board, or the carrier holds WL_nDisable low, or WL_ON is off.\n";
    else
        t = (CONST_STRPTR)".\n";
    while (*t != 0)
        *p++ = *t++;
    *p = 0;
    InitNote(WiFiBase, (CONST_STRPTR)buf);
    FreePooled(WiFiBase->w_MemPool, buf, 512);
}

#ifdef WIFI_STEPLOG
/* TEST build (build.py --steplog), BCM2712 only: append "step N" to a file on
 * disk and close it, BEFORE the step is taken.  Returns 1 when the line is in
 * the file AND the file system answered the flush with success (a handler
 * that does not know the packet cannot keep this build's promise: the caller
 * then makes no start at the first step).  Only from a Process (the init runs in ramlib's, the unit start in
 * the opener's); nothing on a Pi 3/4.  MODE_READWRITE opens the file or makes
 * it (dos V36+); the drawer must exist.
 * A closed file is not yet on the medium: a file system may hold writes back
 * for any time.  So after the Close the file system gets ACTION_FLUSH (a
 * packet dos.library has no call for; its port is fh_Type of the handle, read
 * before the Close) and the step is taken only when that packet has come
 * back.  What a file system does with it is its own matter (FFS up to V40
 * answers at once); the run's record must name the file system. */
int WiFi_StepLog(struct WiFiBase *WiFiBase, ULONG step)
{
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct Library *DOSBase = WiFiBase->w_DosBase;
    char line[12];
    int n = 0, ok = 0;
    BPTR file;

    if (!WiFiBase->w_IsBCM2712 || DOSBase == NULL || FindTask(NULL)->tc_Node.ln_Type != NT_PROCESS)
        return 0;
    line[n++] = 's'; line[n++] = 't'; line[n++] = 'e'; line[n++] = 'p'; line[n++] = ' ';
    if (step >= 100) step = 99;
    if (step >= 10) line[n++] = '0' + (step / 10);
    line[n++] = '0' + (step % 10);
    line[n++] = '\n';
    file = Open((CONST_STRPTR)WIFI_STEPLOG_FILE, MODE_READWRITE);
    if (file != 0)
    {
        struct MsgPort *port = ((struct FileHandle *)BADDR(file))->fh_Type;

        if (Seek(file, 0, OFFSET_END) != -1)    /* on an error: no write at the wrong place */
            ok = (Write(file, line, n) == n);
        Close(file);
        if (port == NULL || !DoPkt(port, ACTION_FLUSH, 0, 0, 0, 0, 0))
            ok = 0;
    }
    return ok;
}
#endif

/* 1.15, BCM2712 only: the board's Wi-Fi address.  The firmware of the Pi puts
 * it into the tree ("local-mac-address" of the node the alias "wifi0" names) and
 * Linux sets it on the chip; without that the chip runs on whatever its own
 * firmware and the macaddr= line of the NVRAM text file give it, the same on
 * every board.  Taken only if 6 bytes, not all zero and not a group address.
 * Called from the unit start, before the address is read back from the chip and
 * before the first bring-up (wifi_bring_up, which ends with BRCMF_C_UP) - Linux
 * sets it before the interface is up too.  The result is read back and goes
 * into the connection log (wifilog): a set the firmware did not take must not
 * pass unseen. */
void WiFi_TreeMAC(struct WiFiBase *WiFiBase)
{
    struct ExecBase *SysBase = WiFiBase->w_SysBase;     /* for TRACE in the trace builds */
    APTR DeviceTreeBase = WiFiBase->w_DeviceTreeBase;
    APTR key, prop;
    CONST_STRPTR path = NULL;
    const UBYTE *mac = NULL;
    ULONG len;
    LONG rc;

    (void)SysBase;
    if (!WiFiBase->w_IsBCM2712 || DeviceTreeBase == NULL || WiFiBase->w_SDIO == NULL)
        return;

    key = DT_OpenKey((CONST_STRPTR)"/aliases");
    if (key == NULL)
        return;
    prop = DT_FindProperty(key, (CONST_STRPTR)"wifi0");
    if (prop != NULL)
    {
        len = DT_GetPropLen(prop);
        path = DT_GetPropValue(prop);
        if (path == NULL || len < 2 || len > 128 || path[len - 1] != 0)
            path = NULL;
    }
    DT_CloseKey(key);
    if (path == NULL)
        return;

    key = DT_OpenKey(path);
    if (key == NULL)
        return;
    prop = DT_FindProperty(key, (CONST_STRPTR)"local-mac-address");
    if (prop != NULL && DT_GetPropLen(prop) == 6)
        mac = DT_GetPropValue(prop);
    DT_CloseKey(key);

    if (mac == NULL || (mac[0] & 1) != 0 || (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0)
        return;

    rc = PacketSetVar(WiFiBase->w_SDIO, "cur_etheraddr", mac, 6);
    {
        UBYTE now[6] = { 0, 0, 0, 0, 0, 0 };
        ULONG same = 1;
        int i;

        PacketGetVar(WiFiBase->w_SDIO, "cur_etheraddr", now, 6);
        for (i = 0; i < 6; i++)
            if (now[i] != mac[i])
                same = 0;
        CLOG(WiFiBase, "address from the device tree: set rc %ld, the chip %s", (ULONG)rc,
             (ULONG)(same ? "has it" : "did NOT take it and keeps its own"));
    }
}

struct WiFiBase * WiFi_Init(REGARG(struct WiFiBase *base, "d0"), REGARG(BPTR seglist, "a0"), 
                            REGARG(struct ExecBase *SysBase, "a6"))
{
    APTR DeviceTreeBase;
    struct WiFiBase *WiFiBase = base;

    D(bug("[WiFi] WiFi_Init(%08lx, %08lx, %08lx)\n", (ULONG)base, seglist, (ULONG)SysBase));

    /* 1.14: the fields the refusal and expunge paths test (device.c) are cleared
     * here, not left to MakeLibrary(): its Autodoc does not promise a cleared
     * data area.  Nothing has set them before this point (the MNI build hands in
     * a MEMF_CLEAR base). */
    WiFiBase->w_Unit = NULL;
    WiFiBase->w_SDIO = NULL;
    WiFiBase->w_DosBase = NULL;
    WiFiBase->w_Expunging = 0;

    /* Create mem pool for internal use */
    WiFiBase->w_MemPool = CreatePool(MEMF_ANY, 16384, 4096);

    WiFiBase->w_SegList = seglist;
    WiFiBase->w_SysBase = SysBase;
    WiFiBase->w_UtilityBase = OpenLibrary((CONST_STRPTR)"utility.library", 0);
    WiFiBase->w_Device.dd_Library.lib_Revision = WIFIPI_REVISION;
    
    /* Mailbox request buffer.  Align to the ARM cache line (64 bytes on
     * BCM2710/2711), not the 68040's 32: Emu68 68040.library 2.0 maintains
     * whole ARM lines and CachePostDMA cleans the two end lines before
     * invalidating, so a line shared with another pool allocation could write
     * stale bytes over the firmware's reply.  The largest request is 36 bytes;
     * with AllocPooled's 8-byte alignment the worst-case slack is 56, so both
     * lines stay inside this 512-byte block.  NULL leaves w_SDIO unset, which
     * the callers already treat as init failure. */
    WiFiBase->w_RequestOrig = AllocPooled(WiFiBase->w_MemPool, 512);
    WiFiBase->w_Request = WiFiBase->w_RequestOrig ?
        (APTR)(((ULONG)WiFiBase->w_RequestOrig + 63) & ~63) : NULL;

    WiFiBase->w_DeviceTreeBase = DeviceTreeBase = OpenResource((CONST_STRPTR)"devicetree.resource");

    /* 1.14: nothing below may touch hardware before FindHardware() has said
     * that this is a board the driver knows and has found all three register
     * bases in the device tree.  The bases are NULL until then (the expunge
     * path in device.c tests w_MailBox). */
    WiFiBase->w_MailBox = NULL;
    WiFiBase->w_SDIOBase = NULL;
    WiFiBase->w_GPIOBase = NULL;
    WiFiBase->w_TimerCLO = NULL;        /* 1.15: WiFi_Now() gives 0 until FindHardware() has set it */
    WiFiBase->w_IsBCM2712 = 0;
    WiFiBase->w_InitStep = 0;

    if (DeviceTreeBase && WiFiBase->w_Request && FindHardware(WiFiBase, DeviceTreeBase))
    {
        /* 1.15: everything from here to the closing brace marked "Pi 3/4 only"
         * is 1.14's set-up of the BCM2835/2711 pins, clock, WL_ON and antenna
         * through the GPIO block and the mailbox.  A BCM2712 has neither here
         * (both bases are NULL): the kernel did that work.  The block is not
         * re-indented, so that its lines stay comparable with 1.14. */
        if (!WiFiBase->w_IsBCM2712)
        {

        D(bug("[WiFi] Configuring GPIO alternate functions\n"));

        ULONG tmp = rd32(WiFiBase->w_GPIOBase, 0x0c);
        tmp &= 0xfff;       // Leave data for GPIO 30..33 intact
        tmp |= 0x3ffff000;  // GPIO 34..39 are ALT3 now
        wr32(WiFiBase->w_GPIOBase, 0x0c, tmp);

        D(bug("[WiFi] Enabling pull-ups \n"));

        tmp = rd32(WiFiBase->w_GPIOBase, 0xec);
        tmp &= 0xffff000f;  // Clear PU/PD setting for GPIO 34..39
        tmp |= 0x00005540;  // 01 in 35..59 == pull-up
        wr32(WiFiBase->w_GPIOBase, 0xec, tmp);
#if 0
        D(bug("[WiFi] Enable GPCLK2, 32kHz on GPIO43 and output on GPIO41\n"));

        tmp = rd32(WiFiBase->w_GPIOBase, 0x10);
        tmp &= ~(7 << 9);   // Clear ALT-config for GPIO43
        tmp |= 4 << 9;      // GPIO43 to ALT0 == low speed clock
        tmp &= ~(7 << 3);   // Clear ALT-config for GPIO41
        tmp |= 1 << 3;      // Set GPIO41 as output
        wr32(WiFiBase->w_GPIOBase, 0x10, tmp);

        D(bug("[WiFi] GP2CTL = %08lx\n", rd32((void*)0xf2101000, 0x80)));
        D(bug("[WiFi] GP2DIV = %08lx\n", rd32((void*)0xf2101000, 0x84)));

        D(bug("[WiFi] Setting GPCLK2 to 32kHz\n"));

        D(bug("[WiFi] Stopping clock...\n"));
        wr32((void*)0xf2101000, 0x80, 0x5a000000 | (rd32((void*)0xf2101000, 0x80) & ~0x10));

        while(rd32((void*)0xf2101000, 0x80) & 0x80);

        D(bug("[WiFi] Clock stopped, GP2CTL = %08lx...\n", rd32((void*)0xf2101000, 0x80)));

        /* Clock source is oscillator, divier for 32kHz */
        wr32((void*)0xf2101000, 0x80, 0x5a000001);
        wr32((void*)0xf2101000, 0x84, 0x5a249000);

        D(bug("[WiFi] Starting clock...\n"));
        wr32((void*)0xf2101000, 0x80, 0x5a000000 | (rd32((void*)0xf2101000, 0x80) | 0x10));

        while(0 == (rd32((void*)0xf2101000, 0x80) & 0x80));

        D(bug("[WiFi] Clock is up...\n"));

        D(bug("[WiFi] GP2CTL = %08lx\n", rd32((void*)0xf2101000, 0x80)));
        D(bug("[WiFi] GP2DIV = %08lx\n", rd32((void*)0xf2101000, 0x84)));
#endif
        D(bug("[WiFi] Enabling EMMC clock\n"));
        ULONG clk = get_clock_state(1, WiFiBase);
        D(bug("[WiFi] Old clock state: %lx\n", clk));
        set_clock_state(1, 1, WiFiBase);
        clk = get_clock_state(1, WiFiBase);
        D(bug("[WiFi] New clock state: %lx\n", clk));
        clk = get_clock_rate(1, WiFiBase);
        D(bug("[WiFi] Clock speed: %ld MHz\n", clk / 1000000));
        WiFiBase->w_SDIOClock = clk;

#if defined(WIFI_KEEP_WLON)
        /* 1.13 (10.12.2026, BoingTooth report), default (build.py; --pulse-wlon
         * builds the old pulse for tests): on the Raspberry Pi 3A+ expander
         * line 1 powers Bluetooth too, and the off/on pulse below restarts the
         * Bluetooth controller into a state where it answers every HCI reset
         * with Hardware Error (A2000/Pi 3A+, BoingTooth 1.0 and 2.0, 10.12.2026:
         * Bluetooth died about 1 s after every 1.12 load).  The line is raised
         * only when it is low and never pulsed; the chip is then NOT reset by
         * power on a driver reload (see the expunge in device.c): the SDIO
         * reset in sdio_init() (WIFI_SDIO_RESET) resets the Wi-Fi side. */
        {
            ULONG wl_before = get_extgpio_state(1, WiFiBase);
            if (wl_before == 0)
                set_extgpio_state(1, 1, WiFiBase);
#ifdef WIFI_TRACE
            TRACE(WiFiBase, "wl_on keep: before %ld, after %ld",
                  wl_before, get_extgpio_state(1, WiFiBase));
#endif
            D(bug("[WiFi] WL_ON was %ld, left on\n", wl_before));
        }
#elif defined(WIFI_TRACE)
        {
            /* WL_ON power-cycle diagnostics: line state before, the mailbox
             * acknowledge word (0x80000000 = success) and duration of each
             * SET call, the low time actually seen by the chip (end of the
             * "off" call to end of the "on" call, CLO microseconds) and the
             * line state after. */
            ULONG wl_before = get_extgpio_state(1, WiFiBase);
            ULONG t0 = WiFi_Now(WiFiBase);
            set_extgpio_state(1, 0, WiFiBase);
            ULONG ack0 = LE32(((volatile ULONG *)WiFiBase->w_Request)[1]);
            ULONG t1 = WiFi_Now(WiFiBase);
            set_extgpio_state(1, 1, WiFiBase);
            ULONG ack1 = LE32(((volatile ULONG *)WiFiBase->w_Request)[1]);
            ULONG t2 = WiFi_Now(WiFiBase);
            ULONG wl_after = get_extgpio_state(1, WiFiBase);
            TRACE(WiFiBase, "wl_on before %ld, off ack %lx %ldus, on ack %lx, low %ldus, after %ld",
                  wl_before, ack0, t1 - t0, ack1, t2 - t1, wl_after);
        }
#else
        set_extgpio_state(1, 0, WiFiBase);
        set_extgpio_state(1, 1, WiFiBase);
#endif
       
        APTR ant2_key = DT_OpenKey((CONST_STRPTR)"/soc/firmware/gpio/ant2");
        if (ant2_key)
        {
            const ULONG * ext_gpio = DT_GetPropValue(DT_FindProperty(ant2_key, (CONST_STRPTR)"gpios"));
            if (DT_FindProperty(ant2_key, (CONST_STRPTR)"output-high"))
            {
                D(bug("[WiFI] Setting ext GPIO %ld to 1\n", *ext_gpio));
                set_extgpio_state(*ext_gpio, 1, WiFiBase);
            }
            else
            {
                D(bug("[WiFI] Setting ext GPIO %ld to 0\n", *ext_gpio));
                set_extgpio_state(*ext_gpio, 0, WiFiBase);
            }
        }

        APTR ant1_key = DT_OpenKey((CONST_STRPTR)"/soc/firmware/gpio/ant1");
        if (ant1_key)
        {
            const ULONG * ext_gpio = DT_GetPropValue(DT_FindProperty(ant1_key, (CONST_STRPTR)"gpios"));
            if (DT_FindProperty(ant1_key, (CONST_STRPTR)"output-high"))
            {
                D(bug("[WiFI] Setting ext GPIO %ld to 1\n", *ext_gpio));
                set_extgpio_state(*ext_gpio, 1, WiFiBase);
            }
            else
            {
                D(bug("[WiFI] Setting ext GPIO %ld to 0\n", *ext_gpio));
                set_extgpio_state(*ext_gpio, 0, WiFiBase);
            }
        }
        
        D(bug("[WiFi] EXT GPIO:"));
        for (int i=0; i < 8; i++)
        {
            D(bug(" %ld", get_extgpio_state(i, WiFiBase)));
        }
        D(bug("\n"));

        }   /* Pi 3/4 only */

        if (FindTask(NULL)->tc_Node.ln_Type == NT_PROCESS)
        {
            WiFiBase->w_DosBase = OpenLibrary((CONST_STRPTR)"dos.library", 0);
        }
        else
            D(bug("[WiFi] I'm a task\n"));

        TRACE(WiFiBase, "init: sdio_init start, task %lx", (ULONG)FindTask(NULL));
        struct SDIO * sdio = NULL;
        /* 1.15: on a BCM2712 the clock's address comes from the tree; before
         * any wait depends on it, see that it counts.  If it stands, no wait
         * of the driver would ever end: no start. */
#ifdef WIFI_STEPLOG
        /* TEST build: no step is taken that could not be written down first */
        if (WiFiBase->w_IsBCM2712 && !WiFi_StepLog(WiFiBase, WIFI_STEP_CLOCKCHECK))
            InitNote(WiFiBase, (CONST_STRPTR)"CAOSwifi steplog build: " WIFI_STEPLOG_FILE " cannot be written, or the file system refused the flush. No start.\n");
        else
#endif
        if (WiFiBase->w_IsBCM2712 && !ClockCounts(WiFiBase))
            InitNote(WiFiBase, (CONST_STRPTR)"CAOSwifi: the timer at the address the device tree gives does not count. No start.\n");
        else
        {
            sdio = sdio_init(WiFiBase);
            if (sdio == NULL && WiFiBase->w_IsBCM2712)
                InitNote2712(WiFiBase);
        }
        TRACE(WiFiBase, "init: sdio_init -> %lx", (ULONG)sdio);
        if (sdio)
        {
            WiFiBase->w_SDIO = sdio;
#ifdef WIFI_STEPLOG
            WiFi_StepLog(WiFiBase, WIFI_STEP_CHIP);
#endif
            int chip_ok = chip_init(sdio);
            TRACE(WiFiBase, "init: chip_init -> %ld", (ULONG)chip_ok);
            if (chip_ok)
            {
                struct WiFiUnit *unit; 
#ifdef WIFI_STEPLOG
                WiFi_StepLog(WiFiBase, WIFI_STEP_RECEIVER);
#endif
                StartPacketReceiver(sdio);
                unit = AllocPooledClear(WiFiBase->w_MemPool, sizeof(struct WiFiUnit));
                unit->wu_Base = WiFiBase;

                InitSemaphore(&unit->wu_Lock);
                InitSemaphore(&unit->wu_ScanSem);   /* 1.11, before any scan can start */
                _NewList(&unit->wu_Openers);
                _NewList(&unit->wu_MulticastRanges);
                _NewList(&unit->wu_TypeTrackers);
                
#ifndef WIFI_MNI
                /* The SANA-II command/scan task.  The MNI build keeps the unit
                 * (ProcessEvent/RX use its state + lists) but drives bring-up
                 * directly, so it does not start this task. */
                StartUnitTask(unit);
#endif
                WiFiBase->w_Unit = unit;
            }
        }
    }

#ifdef WIFI_STEPLOG
    WiFi_StepLog(WiFiBase, WIFI_STEP_INITDONE);
#endif
    D(bug("[WiFi] WiFi_Init done\n"));
    TRACE(WiFiBase, "init: done, unit %lx", (ULONG)WiFiBase->w_Unit);

    return WiFiBase;
}
