#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define IEC_COMMANDS_H
#define IEC_BUS_H
#define __ippclient_h_
#define OPTIONS_H
#define DEBUG_LOG(...) ((void)0)

#include "../src/printer-attr.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint8_t BYTE;
typedef unsigned int UINT;
typedef int FRESULT;
struct FIL {};
struct FILINFO { unsigned int fsize; };
enum { FR_OK, FR_INVALID_NAME, FR_EXIST, FR_NO_FILE };
enum { FA_READ = 1, FA_CREATE_ALWAYS = 2, FA_WRITE = 4 };

static FRESULT f_stat(const char *, FILINFO *) { return FR_NO_FILE; }
static FRESULT f_mkdir(const char *) { return FR_EXIST; }
static FRESULT f_open(FIL *, const char *, int) { return FR_OK; }
static FRESULT f_read(FIL *, void *, UINT, UINT *read) { *read = 0; return FR_OK; }
static FRESULT f_write(FIL *, const void *, UINT count, UINT *written)
{ *written = count; return FR_OK; }
static FRESULT f_close(FIL *) { return FR_OK; }
static void MsDelay(int) {}

class IEC_Bus
{
public:
    explicit IEC_Bus(u8) {}
    void SetDeviceID(u8) {}
    void Reset() {}
    void LetSRQBePulledHigh() {}
    void WaitMicroSeconds(int) {}
};

class IEC_Commands
{
public:
    enum UpdateAction { NONE, RESET };
    explicit IEC_Commands(IEC_Bus *) {}
    void SetDeviceId(u8) {}
    void SimulateIECBegin() {}
    UpdateAction SimulateIECUpdate() { return NONE; }
    void Reset() {}
};

class IPPClient
{
public:
    IPPClient(void *, const char *) {}
    bool Connect(const char *) { return true; }
    void get_attributes(PrinterAttr &) {}
    bool Print(const char *, size_t, const char *) { return true; }
};

class Options
{
public:
    std::string driver;
    const char *GetPrDriver() const { return driver.c_str(); }
    const char *GetPrPath() const { return "prn-out"; }
    const char *GetPrHost() const { return ""; }
    bool NetworkOn() const { return false; }
    bool GetPrSound() const { return false; }
};

struct TestKernel
{
    void playsound(int) {}
    void *get_mTLSSimple() { return nullptr; }
} Kernel;

Options options;

#include "../src/printer.cpp"

struct DriverCall
{
    std::string driver;
    std::vector<std::string> args;
};

static std::vector<DriverCall> calls;
static int vice_finishes, ultimate_finishes, petlp_finishes;

static int record_call(const char *driver, int argc, char **argv)
{
    DriverCall call;
    call.driver = driver;
    for (int i = 0; i < argc; ++i)
        call.args.push_back(argv[i]);
    assert(argv[argc] == nullptr);
    calls.push_back(call);
    return 0;
}

extern "C" int vicepr_main(int argc, char **argv, PrinterAttr *)
{ return record_call("vice", argc, argv); }
extern "C" int ultimatepr_main(int argc, char **argv, PrinterAttr *)
{ return record_call("ultimate", argc, argv); }
extern "C" int petlp_main(int, char **, PrinterAttr *)
{ calls.push_back({"petlp", {}}); return 0; }
extern "C" int pi1541_printline(BYTE *, size_t, int) { return 0; }
extern "C" int pi1541_close() { ++petlp_finishes; return 0; }
extern "C" int vicepr_finish() { ++vice_finishes; return 0; }
extern "C" int ultimatepr_finish() { ++ultimate_finishes; return 0; }

static std::string argument(const DriverCall &call, const std::string &name)
{
    for (size_t i = 0; i + 1 < call.args.size(); ++i)
        if (call.args[i] == name)
            return call.args[i + 1];
    assert(false);
    return "";
}

static void test_raster(const char *configured, u8 id, const char *expected_driver,
                        const char *expected_model, u8 expected_id)
{
    options.driver = configured;
    calls.clear();
    vice_finishes = ultimate_finishes = petlp_finishes = 0;
    Printer printer(id, true);
    assert(printer.get_deviceid() == expected_id);
    assert(printer.get_driver() == (std::string(expected_driver) == "vice"
                                       ? expected_model : expected_driver));
    printer.add2buffer('A', 0);
    printer.add2buffer('B', 7);
    std::string result;
    printer.flush(configured, result);
    assert(calls.size() == 4);
    for (size_t i = 0; i < calls.size(); ++i)
    {
        assert(calls[i].driver == expected_driver);
        assert(argument(calls[i], calls[i].driver == "vice" ? "--drv" : "--model")
               == expected_model);
        assert(argument(calls[i], "--secaddr") == (i % 2 == 0 ? "0" : "7"));
        assert(calls[i].args[1] == (i < 2
            ? (calls[i].driver == "vice" ? "--gfx" : "--png") : "--pdf"));
        assert(calls[i].args.size() == (i < 2 ? 7u : 9u));
        if (i >= 2)
            assert(argument(calls[i], "--pwg").find(".pwg") != std::string::npos);
    }
    assert(vice_finishes == (std::string(expected_driver) == "vice" ? 2 : 0));
    assert(ultimate_finishes == (std::string(expected_driver) == "ultimate" ? 2 : 0));
}

int main()
{
    const char *vice_models[] = {"mps801", "mps802", "mps803", "nl10", "mps1520"};
    for (const char *model : vice_models)
        test_raster(model, 4, "vice", model, std::string(model) == "mps1520" ? 6 : 4);
    test_raster("ultimate-cbm", 5, "ultimate", "cbm", 5);
    test_raster("ultimate-epson", 4, "ultimate", "epsonfx80", 4);
    test_raster("ultimate-ibmpp", 4, "ultimate", "ibmpp", 4);
    test_raster("ultimate-ibmgp", 4, "ultimate", "ibmgp", 4);
    test_raster("ultimate-epson", 6, "vice", "mps1520", 6);

    options.driver = "petlp";
    calls.clear();
    vice_finishes = ultimate_finishes = petlp_finishes = 0;
    Printer printer(4, true);
    printer.add2buffer('A', 7);
    std::string result;
    printer.flush("petlp", result);
    assert(calls.size() == 2);
    assert(calls[0].driver == "vice");
    assert(argument(calls[0], "--drv") == "mps803");
    assert(argument(calls[0], "--secaddr") == "7");
    assert(calls[1].driver == "petlp");
    assert(vice_finishes == 1 && petlp_finishes == 1 && ultimate_finishes == 0);
}
