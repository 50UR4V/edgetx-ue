// UltraEdge 3.x: native tests of the companion overlay itself (companion_emit.cpp + the ue_cfg_<area>.cpp files).
//
// Built only into a test build with USB_COMPANION=ON (see the UltraEdge 3.x notes) runs one for every radio it tests): then the
// overlay is part of the simulator library, and these tests call its real handlers through the SIMU-only entry points at
// the end of companion_emit.cpp, decoding what the radio sends from the two USB functions stubbed below.
// R-COMPANION-GAPS foundation (F): the area dispatch, the row tails, the live refusal on the message path and the
// live-save RF keep with its push ACK flag (owner Q1, 2026-12-08).

#include "gtests.h"

#if defined(USB_COMPANION)
#include <string>
#include <vector>
#include <initializer_list>
#include <sys/stat.h>
#include "storage/sdcard_yaml.h"
#include "storage/sdcard_common.h"
#include "location.h"
#include "telemetry/telemetry.h"
#include "input_mapping.h"
#include "../thirdparty/ultraedge/ue_cfg_core.h"
#include "../thirdparty/ultraedge/ue_checklist.h"
#include "storage/yaml/yaml_node.h"
#include "warning_checks.h"
#include "alerts.h"
#include "../thirdparty/ultraedge/ue_hw.h"
#include "../thirdparty/ultraedge/ue_ports.h"
#include "serial.h"
#if defined(BLUETOOTH)
  #include "bluetooth_driver.h"
#endif
#include "analogs.h"
#include "hal/adc_driver.h"
#include "hal/switch_driver.h"
#include <algorithm>

using namespace ultraedge;

// ---- the USB serial the companion writes to (the simulator has none): capture it -----------------------------------
static std::vector<uint8_t> s_ueOut;
void usbSerialPutc(void*, uint8_t c) { s_ueOut.push_back(c); }
bool usbStarted() { return true; }
void usbStop() {}   // colour radio_setup.cpp (ueconn::setUsbNow) links it on TX16S; the simulator has no USB driver
uint32_t usbSerialFreeSpace() { return 4096; }
void usbSerialSetReceiveDataCb(void*, void (*)(uint8_t*, uint32_t)) {}
void (*usbSerialGetReceiveDataCb(void))(uint8_t*, uint32_t) { return nullptr; }

// ---- companion_emit.cpp, SIMU only ----------------------------------------------------------------------------------
size_t ueTestCfgGet(uint16_t id, uint8_t* out);
uint8_t ueTestCfgSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len);
bool ueTestPageRow(uint16_t page, uint16_t idx, RowDef& r, char* buf);
bool ueTestWriteIsStructural(uint16_t id);
void ueTestFrame(const Message& m);
void ueTestSetAreaHooks(uint8_t area, const UeCfgAreaHooks* h);
void ueTestSetUsbSerialUp(bool up);

struct UeFrame { uint8_t type; std::vector<uint8_t> p; };
static std::vector<UeFrame> ueSent()   // every frame the radio sent since the last call
{
  std::vector<UeFrame> out;
  Decoder d;
  d.setCallback([](const Message& m, void* u) {
    static_cast<std::vector<UeFrame>*>(u)->push_back({m.type, std::vector<uint8_t>(m.payload, m.payload + m.len)});
  }, &out);
  d.feed(s_ueOut.data(), s_ueOut.size());
  s_ueOut.clear();
  return out;
}
static void ueSend(uint8_t type, const std::vector<uint8_t>& p, uint8_t seq = 7)
{
  Message m; m.type = type; m.seq = seq; m.payload = p.data(); m.len = (uint16_t)p.size();
  ueTestFrame(m);
}
static void ueAttach()
{
  ueSend(MSG_HELLO, {PROTO_VERSION, 0, 0, 0, 0, ROLE_PHONE, (uint8_t)CAP_STRUCTURED, 0, 0, 0});
  s_ueOut.clear();
}
static std::vector<uint8_t> le16(uint16_t v) { return {(uint8_t)(v & 0xFF), (uint8_t)(v >> 8)}; }

class Ue3xCompanion : public EdgeTxTest {
 protected:
  void SetUp() override { EdgeTxTest::SetUp(); telemetryStreaming = 0; s_ueOut.clear(); ueAttach(); }
  void TearDown() override
  {
    for (uint8_t a = 1; a < uecfg::AREA_RESERVED; a++) ueTestSetAreaHooks(a, nullptr);
    ueTestSetUsbSerialUp(false);
    telemetryStreaming = 0;
    EdgeTxTest::TearDown();
  }
};

// ---- test hooks: an area that answers one id and adds one row -------------------------------------------------------
static uint16_t s_hookSetId = 0;
static bool testGet(uint16_t id, uint8_t* out, size_t& n) { if (id != CFG_GEN_LIGHT_OFF) return false; n = vU16(id, 42, out); return true; }
static bool testSet(uint16_t id, uint8_t, const uint8_t*, uint8_t, uint8_t& nack) { s_hookSetId = id; nack = 0; return true; }
static bool testRow(uint16_t, uint16_t idx, RowDef& r, char*)
{
  if (idx != 0) return false;
  mkField(r, CFG_GEN_LIGHT_OFF, T_U16, 0, 600, 5, "Light off", "s", nullptr, 0, IC_NONE);
  return true;
}
static const UeCfgAreaHooks TEST_HOOKS = {testGet, testSet, testRow};
// an area that adds nothing: the page's own rows only
static bool noGet(uint16_t, uint8_t*, size_t&) { return false; }
static bool noSet(uint16_t, uint8_t, const uint8_t*, uint8_t, uint8_t&) { return false; }
static bool noRow(uint16_t, uint16_t, RowDef&, char*) { return false; }
static const UeCfgAreaHooks NO_HOOKS = {noGet, noSet, noRow};

static uint16_t ueRowCount(uint16_t page)
{
  RowDef r; char buf[16]; uint16_t n = 0;
  while (ueTestPageRow(page, n, r, buf) && n < 200) n++;
  return n;
}

TEST_F(Ue3xCompanion, reservedIdsAnswerUnknownFieldAndNothingAliases)
{
  uint8_t out[4 + 72];
  // reserved / out-of-range ids after both lines (model: F, a, b, c; radio: d, e, f): ids a batch now answers are gone
  for (uint16_t id : {(uint16_t)87, (uint16_t)0xB0FF,
                      (uint16_t)(CFG_FS_BASE + MAX_OUTPUT_CHANNELS), (uint16_t)CFG_FS_LINK_BASE, (uint16_t)0xB200, (uint16_t)(CFG_SER_BASE | 0x0F),   // a port sub that doesn't exist (0x11 is AUX2 power: real on TX16S)
                      // (e) answers its inputs; a sub it doesn't have and past the radio's inputs stay unknown
                      (uint16_t)(CFG_FLEX_BASE | 0x03), (uint16_t)(CFG_FLEX_BASE + 0x3FF),
                      (uint16_t)(CFG_STICKNAME_BASE + 0xFF), (uint16_t)(CFG_SWTYPE_BASE + 0xFF), (uint16_t)0xBA00, (uint16_t)0xBFFF,
                      (uint16_t)(CFG_MOD_BASE | MOD_PROTO),
                      (uint16_t)(CFG_TELEM_BASE + MAX_TELEMETRY_SENSORS * ITEM_STRIDE), (uint16_t)0x9FFF}) {
    EXPECT_EQ(ueTestCfgGet(id, out), 0u) << std::hex << id;
    uint8_t b[2] = {1, 0};
    EXPECT_EQ(ueTestCfgSet(id, T_U16, b, 2), NACK_UNKNOWN_FIELD) << std::hex << id;
  }
  // the neighbours still answer: trainer mix 0, module type, a sensor's label, a switch name
  EXPECT_GT(ueTestCfgGet((uint16_t)(CFG_TRN_BASE | TRN_MUX), out), 0u);
  EXPECT_GT(ueTestCfgGet((uint16_t)(CFG_MOD_BASE | MOD_TYPE), out), 0u);
  EXPECT_GT(ueTestCfgGet((uint16_t)(CFG_TELEM_BASE + TE_LABEL), out), 0u);
  EXPECT_GT(ueTestCfgGet((uint16_t)CFG_SWNAME_BASE, out), 0u);
  // and on the message path: a read of a reserved id is NACKed "unknown field"
  ueSend(MSG_CONFIG_READ, le16(0xB200), 9);
  auto f = ueSent();
  ASSERT_EQ(f.size(), 1u);
  EXPECT_EQ(f[0].type, MSG_NACK);
  EXPECT_EQ(f[0].p, (std::vector<uint8_t>{9, NACK_UNKNOWN_FIELD}));
}

TEST_F(Ue3xCompanion, areaHooksAreReachedAndTheirRowsFollowThePageOwn)
{
  ueTestSetAreaHooks(uecfg::AREA_RADIO, &NO_HOOKS);   // the pages' own rows (batch d adds real ones)
  ueTestSetAreaHooks(uecfg::AREA_HW, &NO_HOOKS);      // and batch e's Analogs page
  ueTestSetAreaHooks(uecfg::AREA_PORTS, &NO_HOOKS);   // and batch f's Ports page
  const uint16_t setupRows = ueRowCount(PAGE_RADIO_SETUP), hwRows = ueRowCount(PAGE_RADIO_HW);
  const uint16_t swRows = ueRowCount(PAGE_RADIO_SWITCHES);
  EXPECT_EQ(ueRowCount(PAGE_RADIO_PORTS), 0u);   // F: the new pages are empty
  EXPECT_EQ(ueRowCount(PAGE_RADIO_ANALOGS), 0u);
  EXPECT_EQ(ueRowCount(PAGE_FAILSAFE), 0u);
  ueTestSetAreaHooks(uecfg::AREA_RADIO, &TEST_HOOKS);
  ueTestSetAreaHooks(uecfg::AREA_HW, &TEST_HOOKS);
  ueTestSetAreaHooks(uecfg::AREA_PORTS, &TEST_HOOKS);
  // Get / Set reach the hook
  uint8_t out[4 + 72];
  ASSERT_EQ(ueTestCfgGet(CFG_GEN_LIGHT_OFF, out), 6u);
  EXPECT_EQ(out[4] | (out[5] << 8), 42);
  uint8_t b[2] = {30, 0}; s_hookSetId = 0;
  EXPECT_EQ(ueTestCfgSet(CFG_GEN_BATT_CAL, T_I16, b, 2), 0);
  EXPECT_EQ(s_hookSetId, CFG_GEN_BATT_CAL);
  // a hook that doesn't answer an id of its area: unknown field
  EXPECT_EQ(ueTestCfgGet(CFG_GEN_BATT_NOW, out), 0u);
  // rows: one more on Radio Setup and Hardware, after their own; the whole of a new page; never on Switches
  EXPECT_EQ(ueRowCount(PAGE_RADIO_SETUP), setupRows + 1);
  EXPECT_EQ(ueRowCount(PAGE_RADIO_HW), hwRows + 1);
  RowDef r; char buf[16];
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_SETUP, setupRows, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_LIGHT_OFF);
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_SETUP, 0, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_BL_MODE);   // the page's own first row is unchanged
  EXPECT_EQ(ueRowCount(PAGE_RADIO_ANALOGS), 1u);
  EXPECT_EQ(ueRowCount(PAGE_RADIO_PORTS), 1u);
  EXPECT_EQ(ueRowCount(PAGE_RADIO_SWITCHES), swRows);
}

// ---- R-COMPANION-GAPS (d): the radio scalars (ue_cfg_radio.cpp) -----------------------------------------------------
static uint8_t ueSet16(uint16_t id, uint8_t type, int v) { uint8_t b[2] = {(uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF)}; return ueTestCfgSet(id, type, b, 2); }
static int ueGet16(uint16_t id) { uint8_t out[4 + 72]; if (ueTestCfgGet(id, out) < 6) return -99999; return (int16_t)(out[4] | (out[5] << 8)); }

TEST_F(Ue3xCompanion, radioScalarsWriteWhatEdgeTxStores)
{
  // backlight off delay: seconds on the link, 5 s steps in g_eeGeneral (stdlcd "Duration")
  EXPECT_EQ(ueSet16(CFG_GEN_LIGHT_OFF, T_U16, 30), 0);
  EXPECT_EQ(g_eeGeneral.lightAutoOff, 6);
  EXPECT_EQ(ueGet16(CFG_GEN_LIGHT_OFF), 30);
  EXPECT_EQ(ueSet16(CFG_GEN_LIGHT_OFF, T_U16, 12), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueSet16(CFG_GEN_LIGHT_OFF, T_U16, 605), NACK_OUT_OF_RANGE);
  EXPECT_EQ(g_eeGeneral.lightAutoOff, 6);
  EXPECT_EQ(ueSet16(CFG_GEN_LIGHT_OFF, T_I16, 30), NACK_BAD_TYPE);
  // default channel order: EdgeTX's index
  uint8_t e = 17;
  EXPECT_EQ(ueTestCfgSet(CFG_GEN_TEMPLATE, T_ENUM, &e, 1), 0);
  EXPECT_EQ(g_eeGeneral.templateSetup, 17);
  e = inputMappingGetMaxChannelOrder();
  EXPECT_EQ(ueTestCfgSet(CFG_GEN_TEMPLATE, T_ENUM, &e, 1), NACK_OUT_OF_RANGE);
  EXPECT_EQ(g_eeGeneral.templateSetup, 17);
  // voice language: one of EdgeTX's codes, stored as two chars
  EXPECT_EQ(ueTestCfgSet(CFG_GEN_TTS_LANG, T_STR, (const uint8_t*)"de", 2), 0);
  EXPECT_EQ(0, strncmp(g_eeGeneral.ttsLanguage, "de", 2));
  uint8_t out[4 + 72];
  ASSERT_EQ(ueTestCfgGet(CFG_GEN_TTS_LANG, out), 6u);
  EXPECT_EQ(0, memcmp(out + 4, "de", 2));
  EXPECT_EQ(ueTestCfgSet(CFG_GEN_TTS_LANG, T_STR, (const uint8_t*)"xx", 2), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueTestCfgSet(CFG_GEN_TTS_LANG, T_STR, (const uint8_t*)"deu", 3), NACK_OUT_OF_RANGE);
  EXPECT_EQ(0, strncmp(g_eeGeneral.ttsLanguage, "de", 2));
  ASSERT_NE(currentLanguagePack, nullptr);   // the pack the radio speaks with follows (never past the table)
  // battery calibration, EdgeTX's -127..127
  EXPECT_EQ(ueSet16(CFG_GEN_BATT_CAL, T_I16, -5), 0);
  EXPECT_EQ(g_eeGeneral.txVoltageCalibration, -5);
  EXPECT_EQ(ueGet16(CFG_GEN_BATT_CAL), -5);
  EXPECT_EQ(ueSet16(CFG_GEN_BATT_CAL, T_I16, 128), NACK_OUT_OF_RANGE);
  // the measured voltage reads; a voltmeter reading the radio can't reach is refused and changes nothing (the simulator's
  // voltage ignores the calibration, so every reading is out of reach here; the maths is host-tested, ue_radio_test.cpp)
  EXPECT_NE(ueGet16(CFG_GEN_BATT_NOW), -99999);   // answered (the simulator reads 0 V)
  EXPECT_EQ(ueSet16(CFG_GEN_BATT_NOW, T_U16, ueGet16(CFG_GEN_BATT_NOW) + 30), NACK_OUT_OF_RANGE);
  EXPECT_EQ(g_eeGeneral.txVoltageCalibration, -5);
}

TEST_F(Ue3xCompanion, radioScalarRowsSitInEdgeTxSectionsByPage)
{
  ueTestSetAreaHooks(uecfg::AREA_RADIO, &NO_HOOKS);
  const uint16_t setupOwn = ueRowCount(PAGE_RADIO_SETUP), hwOwn = ueRowCount(PAGE_RADIO_HW);
  ueTestSetAreaHooks(uecfg::AREA_RADIO, nullptr);
  ASSERT_EQ(ueRowCount(PAGE_RADIO_SETUP), setupOwn + 3);
  ASSERT_EQ(ueRowCount(PAGE_RADIO_HW), hwOwn + 1);
  RowDef r; char buf[16];
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_SETUP, setupOwn, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_LIGHT_OFF); EXPECT_EQ(r.type, T_U16); EXPECT_EQ(r.vmax, 600); EXPECT_EQ(r.vstep, 5);
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_SETUP, setupOwn + 1, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_TTS_LANG); EXPECT_EQ(r.type, T_STR); EXPECT_EQ(r.vmax, 2);
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_SETUP, setupOwn + 2, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_TEMPLATE); EXPECT_EQ(r.type, T_ENUM);
  ASSERT_EQ(r.optCount, inputMappingGetMaxChannelOrder());
  EXPECT_STREQ(r.opts[0], "RETA");
  EXPECT_STREQ(r.opts[17], "TAER");
  EXPECT_STREQ(r.opts[21], "AETR");
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_HW, hwOwn, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_BATT_CAL); EXPECT_EQ(r.vmin, -127); EXPECT_EQ(r.vmax, 127);
  // the measured voltage is never a row (an old app would draw it as an editable number in "Other")
  for (uint16_t page : {(uint16_t)PAGE_RADIO_SETUP, (uint16_t)PAGE_RADIO_HW})
    for (uint16_t i = 0; ueTestPageRow(page, i, r, buf) && i < 200; i++) EXPECT_NE(r.id, CFG_GEN_BATT_NOW);
}

TEST_F(Ue3xCompanion, radioScalarsAreAllowedWhileLive)
{
  telemetryStreaming = 1;
  std::vector<uint8_t> w = le16(CFG_GEN_LIGHT_OFF); w.push_back(T_U16); w.push_back(2); w.push_back(20); w.push_back(0);
  ueSend(MSG_CONFIG_WRITE, w, 13);
  auto f = ueSent();
  ASSERT_FALSE(f.empty());
  EXPECT_EQ(f[0].type, MSG_ACK);
  EXPECT_EQ(g_eeGeneral.lightAutoOff, 4);
  w = le16(CFG_GEN_TTS_LANG); w.push_back(T_STR); w.push_back(2); w.push_back('f'); w.push_back('r');
  ueSend(MSG_CONFIG_WRITE, w, 14);
  f = ueSent();
  ASSERT_FALSE(f.empty());
  EXPECT_EQ(f[0].type, MSG_ACK);
  EXPECT_EQ(0, strncmp(g_eeGeneral.ttsLanguage, "fr", 2));
  telemetryStreaming = 0;
}

TEST_F(Ue3xCompanion, liveRefusalRunsBeforeTheAreaHook)
{
  ueTestSetAreaHooks(uecfg::AREA_PORTS, &TEST_HOOKS);
  std::vector<uint8_t> w = le16(CFG_GEN_INT_MODULE); w.push_back(T_ENUM); w.push_back(1); w.push_back(0);
  telemetryStreaming = 1;   // a receiver is linked: the model may be live
  s_hookSetId = 0;
  ueSend(MSG_CONFIG_WRITE, w, 11);
  auto f = ueSent();
  ASSERT_EQ(f.size(), 1u);
  EXPECT_EQ(f[0].type, MSG_NACK);
  EXPECT_EQ(f[0].p[1], NACK_UNSAFE);
  EXPECT_EQ(s_hookSetId, 0);   // never reached
  telemetryStreaming = 0;
  ueSend(MSG_CONFIG_WRITE, w, 12);
  f = ueSent();
  ASSERT_EQ(f.size(), 1u);
  EXPECT_EQ(f[0].type, MSG_ACK);
  EXPECT_EQ(s_hookSetId, CFG_GEN_INT_MODULE);
}

TEST_F(Ue3xCompanion, moduleTypeAndProtocolRestructure)
{
  EXPECT_TRUE(ueTestWriteIsStructural((uint16_t)(CFG_MOD_BASE | MOD_TYPE)));
  EXPECT_TRUE(ueTestWriteIsStructural((uint16_t)(CFG_MOD_BASE | 0x10 | MOD_PROTO)));
  EXPECT_FALSE(ueTestWriteIsStructural((uint16_t)(CFG_MOD_BASE | MOD_CHANNELS)));
  EXPECT_TRUE(ueTestWriteIsStructural((uint16_t)(CFG_MOD_BASE | MOD_FAILSAFE)));   // (a): shows / hides the failsafe link
  EXPECT_TRUE(ueTestWriteIsStructural((uint16_t)(CFG_MOD_BASE | MOD_SUBTYPE)));    // (b): rows, channels, options change
  EXPECT_TRUE(ueTestWriteIsStructural((uint16_t)(CFG_MOD_BASE | MOD_POWER)));      // (b): R9M power moves the channel range
}

// ---- R-COMPANION-GAPS (e): the hardware config page (ue_cfg_hw.cpp) --------------------------------------------------
static uint8_t ueNSticks() { return adcGetMaxInputs(ADC_INPUT_MAIN); }
static uint8_t ueNFlex() { return adcGetMaxInputs(ADC_INPUT_FLEX); }
static uint16_t ueFlexId(uint8_t i, uint8_t sub) { return (uint16_t)(CFG_FLEX_BASE + (i << 4) + sub); }
static uint8_t ueSet8(uint16_t id, uint8_t type, uint8_t v) { return ueTestCfgSet(id, type, &v, 1); }
static int ueGet8(uint16_t id) { uint8_t out[4 + 72]; if (ueTestCfgGet(id, out) != 5) return -1; return out[4]; }   // T_ENUM / T_BOOL
static uint8_t ueSetStr(uint16_t id, const char* s) { return ueTestCfgSet(id, T_STR, (const uint8_t*)s, (uint8_t)strlen(s)); }
static std::string ueGetStr(uint16_t id)
{
  uint8_t out[4 + 72]; size_t n = ueTestCfgGet(id, out);
  if (n < 4) return "<none>";
  std::string s((const char*)out + 4, out[3]);
  return s.substr(0, s.find('\0'));
}
static void ueClearHwNames()
{
  const char none[LEN_ANA_NAME + 1] = {};
  for (uint8_t i = 0; i < ueNSticks(); i++) analogSetCustomLabel(ADC_INPUT_MAIN, i, none, LEN_ANA_NAME);
  for (uint8_t i = 0; i < ueNFlex(); i++) analogSetCustomLabel(ADC_INPUT_FLEX, i, none, LEN_ANA_NAME);
}
static std::vector<uint8_t> ueHwAnswer()   // MSG_GET_HW → the MSG_HW payload
{
  ueSend(MSG_GET_HW, {}, 21);
  for (auto& f : ueSent()) if (f.type == MSG_HW) return f.p;
  return {};
}
static bool ueHas(const std::vector<uint8_t>& p, const char* s)
{
  return std::search(p.begin(), p.end(), s, s + strlen(s)) != p.end();
}

TEST_F(Ue3xCompanion, hardwarePageDescribesEveryInputInTheMenuOrder)
{
  const uint8_t ns = ueNSticks(), nf = ueNFlex(), nsw = switchGetMaxSwitches();
  ASSERT_GT(ns, 0); ASSERT_GT(nf, 0); ASSERT_GT(nsw, 0);
  EXPECT_EQ(ueRowCount(PAGE_RADIO_ANALOGS), ns + 3 * nf + nsw);
  RowDef r; char buf[16];
  // sticks: their names, labelled as EdgeTX's menu labels them
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_ANALOGS, 0, r, buf));
  EXPECT_EQ(r.id, CFG_STICKNAME_BASE); EXPECT_EQ(r.type, T_STR); EXPECT_EQ(r.vmax, LEN_ANA_NAME);
  EXPECT_STREQ(r.label, analogGetCanonicalName(ADC_INPUT_MAIN, 0));
  // each flex input: type (EdgeTX's names; no Switch on a board without flex switches), invert, name
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_ANALOGS, ns, r, buf));
  EXPECT_EQ(r.id, ueFlexId(0, FX_TYPE)); EXPECT_EQ(r.type, T_ENUM);
  EXPECT_STREQ(r.label, adcGetInputLabel(ADC_INPUT_FLEX, 0));
  EXPECT_EQ(r.optCount, MAX_FLEX_SWITCHES > 0 ? 8 : 7);
  EXPECT_EQ(r.vmax, r.optCount - 1);
  EXPECT_STREQ(r.opts[0], STR_POTTYPES[0]);
  EXPECT_STREQ(r.opts[FLEX_MULTIPOS], STR_POTTYPES[FLEX_MULTIPOS]);
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_ANALOGS, ns + 1, r, buf));
  EXPECT_EQ(r.id, ueFlexId(0, FX_INVERT)); EXPECT_EQ(r.type, T_BOOL);
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_ANALOGS, ns + 2, r, buf));
  EXPECT_EQ(r.id, ueFlexId(0, FX_NAME)); EXPECT_EQ(r.type, T_STR); EXPECT_EQ(r.vmax, LEN_ANA_NAME);
  // switches: the types EdgeTX offers that switch (a 2-position one has no 3POS)
  for (uint8_t i = 0; i < nsw; i++) {
    ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_ANALOGS, ns + 3 * nf + i, r, buf));
    EXPECT_EQ(r.id, CFG_SWTYPE_BASE + i); EXPECT_EQ(r.type, T_ENUM);
    EXPECT_EQ(r.vmax, switchGetMaxType(i)); EXPECT_EQ(r.optCount, switchGetMaxType(i) + 1);
    EXPECT_STREQ(r.label, switchGetDefaultName(i));
    EXPECT_STREQ(r.opts[SWITCH_TOGGLE], STR_SWTYPES[SWITCH_TOGGLE]);
  }
  // a 6-pos still has its invert row (the app hides it): a type change never changes which rows exist
  setPotType(0, FLEX_MULTIPOS);
  EXPECT_EQ(ueRowCount(PAGE_RADIO_ANALOGS), ns + 3 * nf + nsw);
  EXPECT_FALSE(ueTestWriteIsStructural(ueFlexId(0, FX_TYPE)));
  // and the page sits on no other page, and is no tab (an older app would append an unknown page)
  ueSend(MSG_GET_PAGES, {}, 22);
  for (auto& f : ueSent()) if (f.type == MSG_CONFIG_PAGES) EXPECT_FALSE(ueHas(f.p, "Analog"));
}

TEST_F(Ue3xCompanion, hardwareWritesWhatEdgeTxStores)
{
  const potconfig_t before = g_eeGeneral.potsConfig;
  // pot type and invert: EdgeTX's 4 bits per input, neighbours untouched
  EXPECT_EQ(ueSet8(ueFlexId(0, FX_TYPE), T_ENUM, FLEX_SLIDER), 0);
  EXPECT_EQ(getPotType(0), FLEX_SLIDER);
  EXPECT_EQ(ueSet8(ueFlexId(0, FX_INVERT), T_BOOL, 1), 0);
  EXPECT_TRUE(getPotInversion(0));
  EXPECT_EQ((uint64_t)g_eeGeneral.potsConfig, uehw::potPack(before, 0, FLEX_SLIDER, true));
  EXPECT_EQ(ueGet8(ueFlexId(0, FX_TYPE)), FLEX_SLIDER);
  EXPECT_EQ(ueGet8(ueFlexId(0, FX_INVERT)), 1);
  // a 6-pos loses its invert, as in EdgeTX, and refuses one
  EXPECT_EQ(ueSet8(ueFlexId(0, FX_TYPE), T_ENUM, FLEX_MULTIPOS), 0);
  EXPECT_EQ(getPotType(0), FLEX_MULTIPOS);
  EXPECT_FALSE(getPotInversion(0));
  EXPECT_EQ(ueSet8(ueFlexId(0, FX_INVERT), T_BOOL, 1), NACK_OUT_OF_RANGE);
  // types EdgeTX doesn't offer here, and bad shapes
  if (MAX_FLEX_SWITCHES == 0) EXPECT_EQ(ueSet8(ueFlexId(0, FX_TYPE), T_ENUM, FLEX_SWITCH), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueSet8(ueFlexId(0, FX_TYPE), T_ENUM, 8), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueSet16(ueFlexId(0, FX_TYPE), T_U16, FLEX_POT), NACK_BAD_TYPE);
  EXPECT_EQ(getPotType(0), FLEX_MULTIPOS);
  // switch type: switchConfig, None..the switch's max
  const SwitchConfig mx = switchGetMaxType(0);
  EXPECT_EQ(ueSet8(CFG_SWTYPE_BASE, T_ENUM, SWITCH_TOGGLE), 0);
  EXPECT_EQ(g_eeGeneral.switchType(0), SWITCH_TOGGLE);
  EXPECT_EQ(ueGet8(CFG_SWTYPE_BASE), SWITCH_TOGGLE);
  EXPECT_EQ(ueSet8(CFG_SWTYPE_BASE, T_ENUM, (uint8_t)(mx + 1)), NACK_OUT_OF_RANGE);
  EXPECT_EQ(g_eeGeneral.switchType(0), SWITCH_TOGGLE);
  // names: three characters; a shorter one replaces a longer one whole; empty clears; four is refused
  EXPECT_EQ(ueSetStr(CFG_STICKNAME_BASE, "Thr"), 0);
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_MAIN, 0), "Thr");
  EXPECT_EQ(ueSetStr(CFG_STICKNAME_BASE, "A"), 0);
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_MAIN, 0), "A");
  EXPECT_EQ(ueGetStr(CFG_STICKNAME_BASE), "A");
  EXPECT_EQ(ueSetStr(CFG_STICKNAME_BASE, ""), 0);
  EXPECT_FALSE(analogHasCustomLabel(ADC_INPUT_MAIN, 0));
  EXPECT_EQ(ueSetStr(CFG_STICKNAME_BASE, "Rudd"), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueSetStr(ueFlexId(0, FX_NAME), "Lft"), 0);
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_FLEX, 0), "Lft");
  EXPECT_EQ(ueGetStr(ueFlexId(0, FX_NAME)), "Lft");
  // the radio's hardware list (MSG_HW, what the app refetches after these writes) has the new name and type
  std::vector<uint8_t> hw = ueHwAnswer();
  ASSERT_FALSE(hw.empty());
  EXPECT_TRUE(ueHas(hw, "Lft"));
  const uint8_t lft[] = {1, 0, FLEX_MULTIPOS, 3, 'L', 'f', 't'};   // {flex, idx, type, nl, name}
  EXPECT_TRUE(std::search(hw.begin(), hw.end(), lft, lft + sizeof(lft)) != hw.end());
  ueClearHwNames();
}

TEST_F(Ue3xCompanion, hardwareTypesAreRefusedWhileLiveNamesAreNot)
{
  auto write = [](uint16_t id, uint8_t type, std::vector<uint8_t> v, uint8_t seq) {
    std::vector<uint8_t> w = le16(id); w.push_back(type); w.push_back((uint8_t)v.size()); w.insert(w.end(), v.begin(), v.end());
    ueSend(MSG_CONFIG_WRITE, w, seq);
    auto f = ueSent();
    return f.empty() ? std::vector<uint8_t>{} : std::vector<uint8_t>{f[0].type, f[0].p.size() > 1 ? f[0].p[1] : (uint8_t)0};
  };
  const uint8_t potWas = getPotType(0); const SwitchConfig swWas = g_eeGeneral.switchType(0);
  telemetryStreaming = 1;   // a receiver is linked: the model may be live
  EXPECT_EQ(write(ueFlexId(0, FX_TYPE), T_ENUM, {FLEX_SLIDER}, 31), (std::vector<uint8_t>{MSG_NACK, NACK_UNSAFE}));
  EXPECT_EQ(write(ueFlexId(0, FX_INVERT), T_BOOL, {1}, 32), (std::vector<uint8_t>{MSG_NACK, NACK_UNSAFE}));
  EXPECT_EQ(write(CFG_SWTYPE_BASE, T_ENUM, {SWITCH_TOGGLE}, 33), (std::vector<uint8_t>{MSG_NACK, NACK_UNSAFE}));
  EXPECT_EQ(getPotType(0), potWas); EXPECT_FALSE(getPotInversion(0)); EXPECT_EQ(g_eeGeneral.switchType(0), swWas);
  EXPECT_EQ(write(CFG_STICKNAME_BASE, T_STR, {'A', 'i', 'l'}, 34)[0], MSG_ACK);
  EXPECT_EQ(write(ueFlexId(0, FX_NAME), T_STR, {'K', 'n', 'b'}, 35)[0], MSG_ACK);
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_MAIN, 0), "Ail");
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_FLEX, 0), "Knb");
  telemetryStreaming = 0;
  EXPECT_EQ(write(ueFlexId(0, FX_TYPE), T_ENUM, {FLEX_SLIDER}, 36)[0], MSG_ACK);
  EXPECT_EQ(getPotType(0), FLEX_SLIDER);
  ueClearHwNames();
}

TEST_F(Ue3xCompanion, hardwareNamesAndTypesSurviveASaveAndReload)
{
  char tmpDir[] = "/tmp/ue3x_hw_XXXXXX";
  ASSERT_NE(mkdtemp(tmpDir), nullptr);
  mkdir((std::string(tmpDir) + "/RADIO").c_str(), 0755);
  simuFatfsSetPaths(tmpDir, nullptr);
  ASSERT_EQ(ueSetStr(CFG_STICKNAME_BASE + 1, "Elv"), 0);
  ASSERT_EQ(ueSetStr(ueFlexId(0, FX_NAME), "Vol"), 0);
  ASSERT_EQ(ueSet8(ueFlexId(0, FX_TYPE), T_ENUM, FLEX_SLIDER), 0);
  ASSERT_EQ(ueSet8(ueFlexId(0, FX_INVERT), T_BOOL, 1), 0);
  ASSERT_EQ(ueSet8(CFG_SWTYPE_BASE, T_ENUM, SWITCH_2POS), 0);
  const potconfig_t pots = g_eeGeneral.potsConfig;
  ASSERT_EQ(writeGeneralSettings(), nullptr);
  // scramble everything the file must bring back (the names live outside g_eeGeneral)
  ueClearHwNames();
  g_eeGeneral.potsConfig = 0; g_eeGeneral.switchSetType(0, SWITCH_3POS);
  ASSERT_EQ(loadRadioSettingsYaml(false), nullptr);
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_MAIN, 1), "Elv");
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_FLEX, 0), "Vol");
  EXPECT_EQ(getPotType(0), FLEX_SLIDER);
  EXPECT_TRUE(getPotInversion(0));
  EXPECT_EQ(g_eeGeneral.potsConfig, pots);
  EXPECT_EQ(g_eeGeneral.switchType(0), SWITCH_2POS);
  // a cleared name stays cleared through the file too (EdgeTX writes no entry for it, so the radio boots without one:
  // the names start empty at boot, as here)
  ASSERT_EQ(ueSetStr(CFG_STICKNAME_BASE + 1, ""), 0);
  ASSERT_EQ(writeGeneralSettings(), nullptr);
  ueClearHwNames();
  ASSERT_EQ(loadRadioSettingsYaml(false), nullptr);
  EXPECT_FALSE(analogHasCustomLabel(ADC_INPUT_MAIN, 1)) << analogGetCustomLabel(ADC_INPUT_MAIN, 1);
  EXPECT_STREQ(analogGetCustomLabel(ADC_INPUT_FLEX, 0), "Vol");
  ueClearHwNames();
  simuFatfsSetPaths(TESTS_PATH, nullptr);
}

TEST_F(Ue3xCompanion, helloSaysThisRadioDescribesTheNewRadioPages)
{
  ueSend(MSG_HELLO, {PROTO_VERSION, 0, 0, 0, 0, ROLE_PHONE, (uint8_t)CAP_STRUCTURED, 0, 0, 0});
  auto f = ueSent();
  ASSERT_FALSE(f.empty());
  ASSERT_EQ(f[0].type, MSG_HELLO_ACK);
  ASSERT_GE(f[0].p.size(), 10u);
  const uint32_t caps = f[0].p[6] | (f[0].p[7] << 8) | (f[0].p[8] << 16) | ((uint32_t)f[0].p[9] << 24);
  EXPECT_TRUE(caps & CAP_RADIO_PAGES);
}

// ---- R-COMPANION-GAPS (f): the ports page (ue_cfg_ports.cpp) ------------------------------------------------------------
// The test build has no AUX link (UE_AUXLINK off), so the wireless half of the cut-the-link rule is covered by the host
// test (ue_ports_test.cpp); here the USB half, through the real dispatch.
static uint16_t ueSerId(uint8_t port, uint8_t sub) { return (uint16_t)(CFG_SER_BASE + (port << 4) + sub); }
static std::vector<uint8_t> ueWrite(uint16_t id, uint8_t type, std::vector<uint8_t> v, uint8_t seq)
{
  std::vector<uint8_t> w = le16(id); w.push_back(type); w.push_back((uint8_t)v.size()); w.insert(w.end(), v.begin(), v.end());
  ueSend(MSG_CONFIG_WRITE, w, seq);
  auto f = ueSent();
  return f.empty() ? std::vector<uint8_t>{} : std::vector<uint8_t>{f[0].type, f[0].p.size() > 1 ? f[0].p[1] : (uint8_t)0};
}
static const std::vector<uint8_t> UE_ACK = {MSG_ACK, 0};

TEST_F(Ue3xCompanion, portsPageDescribesWhatThisRadioHasInTheMenuOrder)
{
  EXPECT_EQ(ueRowCount(PAGE_RADIO_PORTS), ueports::FIXED_ROWS + ueports::PORT_COUNT * ueports::PORT_FIELDS);
  RowDef r; char buf[16];
  // the internal module: EdgeTX's types, those this radio can't take sent empty (values never shift)
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_PORTS, 0, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_INT_MODULE);
#if defined(HARDWARE_INTERNAL_MODULE)
  EXPECT_TRUE(r.visible);
  EXPECT_EQ(r.type, T_ENUM);
  ASSERT_GT(r.optCount, g_eeGeneral.internalModule);
  EXPECT_STRNE(r.opts[g_eeGeneral.internalModule], "");   // the current type is always offered
  for (uint8_t t = 0; t < r.optCount; t++)
    EXPECT_EQ(*r.opts[t] != 0, t == g_eeGeneral.internalModule || isInternalModuleSupported(t)) << (int)t;
#else
  EXPECT_FALSE(r.visible);
#endif
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_PORTS, 2, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_BT_NAME);
#if defined(BLUETOOTH)
  EXPECT_EQ(r.visible, (bool)IS_BLUETOOTH_CHIP_PRESENT());
  EXPECT_EQ(r.type, T_STR); EXPECT_EQ(r.vmax, LEN_BLUETOOTH_NAME);
#else
  EXPECT_FALSE(r.visible);
#endif
  ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_PORTS, 3, r, buf));
  EXPECT_EQ(r.id, CFG_GEN_ANTENNA);
#if !defined(EXTERNAL_ANTENNA)
  EXPECT_FALSE(r.visible);
#endif
  // every serial port EdgeTX lists: its mode (only the modes it offers on that port), and power where the port has it
  uint8_t ports = 0;
  for (uint8_t p = 0; p < MAX_SERIAL_PORTS; p++) {
    const etx_serial_port_t* port = serialGetPort(p);
    const bool here = port && port->name;
    ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_PORTS, (uint16_t)(ueports::FIXED_ROWS + p * 2), r, buf));
    EXPECT_EQ(r.id, ueSerId(p, SER_MODE));
    EXPECT_EQ(r.visible, here) << (int)p;
    if (here) {
      ports++;
      EXPECT_STREQ(r.label, port->name);
      EXPECT_EQ(r.type, T_ENUM);
      for (uint8_t m = 0; m < r.optCount; m++)
        EXPECT_EQ(*r.opts[m] != 0, m == serialGetMode(p) || isSerialModeAvailable(p, m)) << (int)p << " mode " << (int)m;
      if (p == SP_VCP) { ASSERT_GT(r.optCount, UART_MODE_TELEMETRY); EXPECT_STREQ(r.opts[UART_MODE_TELEMETRY], ""); }   // not on VCP
    }
    ASSERT_TRUE(ueTestPageRow(PAGE_RADIO_PORTS, (uint16_t)(ueports::FIXED_ROWS + p * 2 + 1), r, buf));
    EXPECT_EQ(r.id, ueSerId(p, SER_POWER));
    EXPECT_EQ(r.visible, here && port->set_pwr != nullptr) << (int)p;
  }
#if defined(USB_SERIAL)
  EXPECT_GE(ports, 1);   // at least USB-VCP
#endif
  // not structural: an ACK_RESTRUCTURE re-describes a MODEL page in both app hosts; the app re-describes Ports itself
  EXPECT_FALSE(ueTestWriteIsStructural(CFG_GEN_INT_MODULE));
}

TEST_F(Ue3xCompanion, portsWritesWhatEdgeTxStores)
{
#if defined(USB_SERIAL)
  const int vcpWas = serialGetMode(SP_VCP);
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {UART_MODE_TELEMETRY_MIRROR}, 41), UE_ACK);
  EXPECT_EQ(serialGetMode(SP_VCP), UART_MODE_TELEMETRY_MIRROR);
  EXPECT_EQ(ueGet8(ueSerId(SP_VCP, SER_MODE)), UART_MODE_TELEMETRY_MIRROR);
  // a mode EdgeTX doesn't offer on the port, a mode past the list, the wrong type: refused, nothing stored
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {UART_MODE_TELEMETRY}, 42), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {UART_MODE_COUNT}, 43), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_U16, {0, 0}, 44), (std::vector<uint8_t>{MSG_NACK, NACK_BAD_TYPE}));
  EXPECT_EQ(serialGetMode(SP_VCP), UART_MODE_TELEMETRY_MIRROR);
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_POWER), T_BOOL, {1}, 45), (std::vector<uint8_t>{MSG_NACK, NACK_UNKNOWN_FIELD}));   // no power switch
  serialSetMode(SP_VCP, vcpWas);
#endif
  // a port this radio hasn't got answers "unknown field", read or write
  for (uint8_t p = 0; p < MAX_SERIAL_PORTS; p++) {
    const etx_serial_port_t* port = serialGetPort(p);
    if (port && port->name) continue;
    EXPECT_EQ(ueGet8(ueSerId(p, SER_MODE)), -1) << (int)p;
    EXPECT_EQ(ueWrite(ueSerId(p, SER_MODE), T_ENUM, {0}, 46), (std::vector<uint8_t>{MSG_NACK, NACK_UNKNOWN_FIELD})) << (int)p;
  }
#if defined(HARDWARE_INTERNAL_MODULE)
  // the internal module, as EdgeTX's menu: a type the model's internal module isn't on clears that module
  const uint8_t intWas = g_eeGeneral.internalModule;
  g_model.moduleData[INTERNAL_MODULE].type = MODULE_TYPE_NONE;
  g_model.moduleData[INTERNAL_MODULE].channelsCount = 4;
  EXPECT_EQ(ueWrite(CFG_GEN_INT_MODULE, T_ENUM, {intWas}, 47), UE_ACK);
  EXPECT_EQ(g_eeGeneral.internalModule, intWas);
  EXPECT_EQ(g_model.moduleData[INTERNAL_MODULE].channelsCount, 0);
  uint8_t bad = 0; while (bad < MODULE_TYPE_COUNT && (bad == intWas || isInternalModuleSupported(bad))) bad++;
  if (bad < MODULE_TYPE_COUNT) {
    EXPECT_EQ(ueWrite(CFG_GEN_INT_MODULE, T_ENUM, {bad}, 48), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
    EXPECT_EQ(g_eeGeneral.internalModule, intWas);
  }
#endif
#if defined(BLUETOOTH)
  EXPECT_EQ(ueWrite(CFG_GEN_BT_NAME, T_STR, {'U', 'E', '-', 'Q', 'X', '7', '-', 'L', 'o', 'n'}, 49), UE_ACK);
  EXPECT_EQ(ueGetStr(CFG_GEN_BT_NAME), "UE-QX7-Lon");
  EXPECT_EQ(ueWrite(CFG_GEN_BT_NAME, T_STR, {'S', 'h', 'o', 'r', 't'}, 50), UE_ACK);   // replaces the longer name whole
  EXPECT_EQ(ueGetStr(CFG_GEN_BT_NAME), "Short");
  EXPECT_EQ(0, memcmp(g_eeGeneral.bluetoothName, "Short\0\0\0\0\0", LEN_BLUETOOTH_NAME));
  EXPECT_EQ(ueWrite(CFG_GEN_BT_NAME, T_STR, {'E', 'l', 'e', 'v', 'e', 'n', 'c', 'h', 'a', 'r', 's'}, 51),
            (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
  EXPECT_EQ(ueGetStr(CFG_GEN_BT_NAME), "Short");
  memset(g_eeGeneral.bluetoothName, 0, LEN_BLUETOOTH_NAME);
#else
  EXPECT_EQ(ueWrite(CFG_GEN_BT_NAME, T_STR, {'x'}, 49), (std::vector<uint8_t>{MSG_NACK, NACK_UNKNOWN_FIELD}));
#endif
#if !defined(EXTERNAL_ANTENNA)
  EXPECT_EQ(ueWrite(CFG_GEN_ANTENNA, T_ENUM, {0}, 52), (std::vector<uint8_t>{MSG_NACK, NACK_UNKNOWN_FIELD}));
#endif
}

#if defined(USB_SERIAL)
TEST_F(Ue3xCompanion, aVcpChangeWouldCutTheUsbLinkAndIsRefused)
{
  const int vcpWas = serialGetMode(SP_VCP);
  ueTestSetUsbSerialUp(true);   // the app talks over the USB cable: a new VCP mode would take its receive path
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {UART_MODE_TELEMETRY_MIRROR}, 61), (std::vector<uint8_t>{MSG_NACK, NACK_UNSAFE}));
  EXPECT_EQ(serialGetMode(SP_VCP), vcpWas);
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {(uint8_t)vcpWas}, 62), UE_ACK);   // unchanged: nothing to cut
  ueTestSetUsbSerialUp(false);  // USB unplugged (the app on the wireless link): VCP is free
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {UART_MODE_TELEMETRY_MIRROR}, 63), UE_ACK);
  EXPECT_EQ(serialGetMode(SP_VCP), UART_MODE_TELEMETRY_MIRROR);
  serialSetMode(SP_VCP, vcpWas);
}
#endif

TEST_F(Ue3xCompanion, portsAreRefusedWhileLiveTheBluetoothNameIsNot)
{
  telemetryStreaming = 1;   // a receiver is linked: the model may be live
  const std::vector<uint8_t> unsafe = {MSG_NACK, NACK_UNSAFE};
  EXPECT_EQ(ueWrite(ueSerId(SP_VCP, SER_MODE), T_ENUM, {UART_MODE_NONE}, 71), unsafe);
  EXPECT_EQ(ueWrite(ueSerId(SP_AUX1, SER_POWER), T_BOOL, {0}, 72), unsafe);
  EXPECT_EQ(ueWrite(CFG_GEN_INT_MODULE, T_ENUM, {g_eeGeneral.internalModule}, 73), unsafe);
  EXPECT_EQ(ueWrite(CFG_GEN_INT_BAUD, T_ENUM, {0}, 74), unsafe);
  EXPECT_EQ(ueWrite(CFG_GEN_ANTENNA, T_ENUM, {0}, 75), unsafe);
#if defined(BLUETOOTH)
  EXPECT_EQ(ueWrite(CFG_GEN_BT_NAME, T_STR, {'L', 'i', 'v', 'e'}, 76), UE_ACK);
  EXPECT_EQ(ueGetStr(CFG_GEN_BT_NAME), "Live");
  memset(g_eeGeneral.bluetoothName, 0, LEN_BLUETOOTH_NAME);
#endif
  telemetryStreaming = 0;
}

// ---- Q1: a whole-model save of the active model, live or not, through BEGIN / DATA / END ----------------------------
static std::vector<uint8_t> ueFile(const std::string& path)
{
  std::vector<uint8_t> v; FILE* f = fopen(path.c_str(), "rb"); if (!f) return v;
  int c; while ((c = fgetc(f)) != EOF) v.push_back((uint8_t)c); fclose(f); return v;
}
// Push [file] as the active model; returns the END's MODEL_PUSH_ACK payload.
static std::vector<uint8_t> uePush(const std::vector<uint8_t>& file, const char* fn)
{
  const uint16_t xfer = 0x1234;
  uint16_t crc = crc16(file.data(), file.size());
  std::vector<uint8_t> b = le16(xfer);
  b.push_back(BULK_MODEL_YAML);
  uint32_t n = (uint32_t)file.size();
  for (int i = 0; i < 4; i++) b.push_back((uint8_t)(n >> (8 * i)));
  for (uint8_t c : le16(crc)) b.push_back(c);
  b.push_back((uint8_t)strlen(fn)); for (const char* p = fn; *p; p++) b.push_back((uint8_t)*p);
  ueSend(MSG_MODEL_PUSH_BEGIN, b);
  auto began = ueSent();
  EXPECT_TRUE(!began.empty() && began[0].type == MSG_MODEL_PUSH_ACK && began[0].p.size() >= 3 && began[0].p[2] == 0)
      << "BEGIN refused: " << (began.empty() ? -1 : (int)began[0].type) << " " << (began.empty() || began[0].p.size() < 3 ? -1 : (int)began[0].p[2]);
  for (uint32_t off = 0; off < n; off += 200) {
    uint16_t len = (uint16_t)std::min<uint32_t>(200, n - off);
    std::vector<uint8_t> d = le16(xfer);
    for (int i = 0; i < 4; i++) d.push_back((uint8_t)(off >> (8 * i)));
    for (uint8_t c : le16(len)) d.push_back(c);
    d.insert(d.end(), file.begin() + off, file.begin() + off + len);
    ueSend(MSG_MODEL_PUSH_DATA, d);
  }
  for (auto& f : ueSent()) EXPECT_FALSE(f.type == MSG_MODEL_PUSH_ACK && f.p.size() >= 3 && f.p[2] != 0) << "DATA refused: " << (int)f.p[2];
  ueSend(MSG_MODEL_PUSH_END, le16(xfer));
  for (auto& f : ueSent()) if (f.type == MSG_MODEL_PUSH_ACK) return f.p;
  return {};
}

TEST_F(Ue3xCompanion, liveSaveKeepsTheRadioRfAndSaysSo)
{
  char tmpDir[] = "/tmp/ue3x_push_XXXXXX";
  ASSERT_NE(mkdtemp(tmpDir), nullptr);
  std::string models = std::string(tmpDir) + "/MODELS";
  mkdir(models.c_str(), 0755);
  simuFatfsSetPaths(tmpDir, nullptr);
#if defined(STORAGE_MODELSLIST)   // the active model is model01.yml
  strncpy(g_eeGeneral.currModelFilename, "model01.yml", sizeof(g_eeGeneral.currModelFilename));
#else
  g_eeGeneral.currModel = 1;   // getModelNumberStr(1) = "model01"
#endif
  // the radio's model: an XJT internal module with a custom failsafe
  g_model.moduleData[0].type = MODULE_TYPE_XJT_PXX1; g_model.moduleData[0].failsafeMode = FAILSAFE_CUSTOM;
  g_model.failsafeChannels[3] = -400;
  ASSERT_EQ(writeModelYaml("model01.yml"), nullptr);
  const ModelData radio = g_model;
  // the app's file: another failsafe, another value, and a non-RF change (CH2 reversed)
  g_model.moduleData[0].failsafeMode = FAILSAFE_HOLD; g_model.failsafeChannels[3] = 250; g_model.limitData[1].revert = 1;
  ASSERT_EQ(writeModelYaml("variant.yml"), nullptr);
  std::vector<uint8_t> file = ueFile(models + "/variant.yml");
  ASSERT_FALSE(file.empty());
  // and a file with the radio's own RF (only CH2 reversed)
  g_model = radio; g_model.limitData[1].revert = 1;
  ASSERT_EQ(writeModelYaml("same.yml"), nullptr);
  std::vector<uint8_t> sameRf = ueFile(models + "/same.yml");
  g_model = radio;

  // live: applied, but the radio keeps its own RF and failsafe, and the ACK says so ({xfer, 0, 0, PUSH_ACK_KEPT_RF})
  telemetryStreaming = 1;
  std::vector<uint8_t> ack = uePush(file, "model01.yml");
  EXPECT_EQ(ack, (std::vector<uint8_t>{0x34, 0x12, 0, 0, PUSH_ACK_KEPT_RF}));
  EXPECT_EQ(g_model.limitData[1].revert, 1);                       // the rest of the file is in
  EXPECT_EQ(g_model.moduleData[0].failsafeMode, FAILSAFE_CUSTOM);  // the radio's RF stayed
  EXPECT_EQ(g_model.failsafeChannels[3], -400);
  EXPECT_EQ(0, memcmp(g_model.moduleData, radio.moduleData, sizeof(radio.moduleData)));

  // live, a file whose RF is the radio's own: nothing kept, a plain commit (no note in the app)
  ack = uePush(sameRf, "model01.yml");
  EXPECT_EQ(ack, (std::vector<uint8_t>{0x34, 0x12, 0}));

  // not live: the file's values stand, plain commit
  telemetryStreaming = 0;
  ack = uePush(file, "model01.yml");
  EXPECT_EQ(ack, (std::vector<uint8_t>{0x34, 0x12, 0}));
  EXPECT_EQ(g_model.moduleData[0].failsafeMode, FAILSAFE_HOLD);
  EXPECT_EQ(g_model.failsafeChannels[3], 250);

  simuFatfsSetPaths(TESTS_PATH, nullptr);
}

// ---- R-COMPANION-GAPS (a): the model checklist -----------------------------------------------------------------------
static std::string ueCfgStr(uint16_t id)   // a T_STR CONFIG_VALUE as text
{
  uint8_t out[4 + 72]; size_t n = ueTestCfgGet(id, out);
  if (n < 4 || out[2] != T_STR) return "<none>";
  return std::string((const char*)out + 4, out[3]);
}
static void ueWriteFile(const std::string& path, const char* text) { FILE* f = fopen(path.c_str(), "wb"); fputs(text, f); fclose(f); }
static void ueSetName(const char* nm)   // the active model's name, as the model list and g_model hold it
{
  memset(g_model.header.name, 0, sizeof(g_model.header.name)); strncpy(g_model.header.name, nm, sizeof(g_model.header.name));
#if !defined(STORAGE_MODELSLIST)
  memcpy(modelHeaders[g_eeGeneral.currModel].name, g_model.header.name, sizeof(g_model.header.name));
#endif
}

TEST_F(Ue3xCompanion, checklistTogglesAreModelSetupRowsAndWritable)
{
  const uint16_t n = ueRowCount(PAGE_MODEL_SETUP);
  RowDef r; char buf[16];
  ASSERT_TRUE(ueTestPageRow(PAGE_MODEL_SETUP, n - 2, r, buf));
  EXPECT_EQ(r.id, CFG_CHECKLIST_SHOW); EXPECT_EQ(r.type, T_BOOL); EXPECT_EQ(r.kind, ROW_FIELD);
  ASSERT_TRUE(ueTestPageRow(PAGE_MODEL_SETUP, n - 1, r, buf));
  EXPECT_EQ(r.id, CFG_CHECKLIST_INTERACTIVE); EXPECT_EQ(r.type, T_BOOL);
  ASSERT_TRUE(ueTestPageRow(PAGE_MODEL_SETUP, 0, r, buf));
  EXPECT_EQ(r.id, CFG_MODEL_NAME);   // Model Setup's own rows are unchanged
  for (uint16_t i = 0; i < n; i++) { ueTestPageRow(PAGE_MODEL_SETUP, i, r, buf); EXPECT_NE(r.id, CFG_CHECKLIST_FILE); }   // never a row

  // through the message path: write Display checklist on, read it back
  g_model.displayChecklist = 0; g_model.checklistInteractive = 0;
  std::vector<uint8_t> w = le16(CFG_CHECKLIST_SHOW); w.push_back(T_BOOL); w.push_back(1); w.push_back(1);
  telemetryStreaming = 1;   // allowed while live
  ueSend(MSG_CONFIG_WRITE, w, 21);
  auto f = ueSent();
  ASSERT_FALSE(f.empty()); EXPECT_EQ(f[0].type, MSG_ACK);
  EXPECT_EQ(g_model.displayChecklist, 1);
  uint8_t b1[1] = {1};
  EXPECT_EQ(ueTestCfgSet(CFG_CHECKLIST_INTERACTIVE, T_BOOL, b1, 1), 0);
  EXPECT_EQ(g_model.checklistInteractive, 1);
  uint8_t out[4 + 72];
  ASSERT_EQ(ueTestCfgGet(CFG_CHECKLIST_INTERACTIVE, out), 5u); EXPECT_EQ(out[4], 1);
  EXPECT_EQ(ueTestCfgSet(CFG_CHECKLIST_SHOW, T_U16, b1, 1), NACK_BAD_TYPE);
  EXPECT_EQ(ueTestCfgSet(CFG_CHECKLIST_FILE, T_STR, b1, 1), NACK_BAD_TYPE);   // read-only
  telemetryStreaming = 0;
}

TEST_F(Ue3xCompanion, checklistFileIsTheOneModelHasNotesOpens)
{
  char tmpDir[] = "/tmp/ue3x_notes_XXXXXX";
  ASSERT_NE(mkdtemp(tmpDir), nullptr);
  std::string models = std::string(tmpDir) + "/MODELS";
  mkdir(models.c_str(), 0755);
  simuFatfsSetPaths(tmpDir, nullptr);
#if !defined(STORAGE_MODELSLIST)
  g_eeGeneral.currModel = 1;   // model01.yml
#endif
  // the helper spells exactly what EdgeTX's strcat_currentmodelname does, both spellings
  for (const char* nm : {"My Plane", "", " a b ", "ABCDEFGHIJKLMNOP", "Trailing  "}) {
    ueSetName(nm);
    for (uint8_t k = 0; k < 2; k++) {
      char edge[LEN_MODEL_NAME * 3 + 8] = {0};
      *strcat_currentmodelname(edge, k == 0 ? 0 : ' ') = 0;
      char mine[uechecklist::PATH_MAX_LEN + 1];
#if !defined(STORAGE_MODELSLIST)
      ASSERT_GT(uechecklist::candidate(k, modelHeaders[g_eeGeneral.currModel].name, LEN_MODEL_NAME, STR_MODEL, g_eeGeneral.currModel, mine), 0);
#else
      char s[LEN_MODEL_NAME + 1]; uechecklist::stem(g_model.header.name, LEN_MODEL_NAME, k == 0 ? 0 : ' ', nullptr, 0, s); uechecklist::path(s, mine);
#endif
      EXPECT_EQ(std::string(mine), "/MODELS/" + std::string(edge) + ".txt") << "name \"" << nm << "\" spelling " << (int)k;
    }
  }

  ueSetName("My Plane");
  EXPECT_EQ(ueCfgStr(CFG_CHECKLIST_FILE), "");   // no file: no checklist
  EXPECT_FALSE(modelHasNotes());
  ueWriteFile(models + "/My_Plane.txt", "=Battery\n=Rates\n");
  EXPECT_EQ(ueCfgStr(CFG_CHECKLIST_FILE), "/MODELS/My_Plane.txt");   // the second spelling
  EXPECT_TRUE(modelHasNotes());
  ueWriteFile(models + "/My Plane.txt", "x\n");
  EXPECT_EQ(ueCfgStr(CFG_CHECKLIST_FILE), "/MODELS/My Plane.txt");   // the first wins, as in modelHasNotes()
#if !defined(STORAGE_MODELSLIST)
  ueSetName("");   // an empty name is STR_MODEL + (currModel + 1): model01.yml reads MODEL02.txt
  EXPECT_EQ(ueCfgStr(CFG_CHECKLIST_FILE), "");
  ueWriteFile(models + "/MODEL02.txt", "x\n");
  EXPECT_EQ(ueCfgStr(CFG_CHECKLIST_FILE), "/MODELS/MODEL02.txt");
  EXPECT_TRUE(modelHasNotes());
#endif
  // and over the link: CONFIG_READ answers the path
  ueSend(MSG_CONFIG_READ, le16(CFG_CHECKLIST_FILE), 22);
  auto f = ueSent();
  ASSERT_FALSE(f.empty()); EXPECT_EQ(f[0].type, MSG_CONFIG_VALUE);
  simuFatfsSetPaths(TESTS_PATH, nullptr);
}

// The app's acknowledge of alert 6 releases the held checklist check, as the radio's own key does.
TEST_F(Ue3xCompanion, checklistAlertAcknowledgedFromTheAppReleasesTheCheck)
{
  char tmpDir[] = "/tmp/ue3x_check_XXXXXX";
  ASSERT_NE(mkdtemp(tmpDir), nullptr);
  std::string models = std::string(tmpDir) + "/MODELS";
  mkdir(models.c_str(), 0755);
  simuFatfsSetPaths(tmpDir, nullptr);
  ueSetName("Glider");
  ueWriteFile(models + "/Glider.txt", "=Battery\n");
  g_model.displayChecklist = 1;
  g_model.disableThrottleWarning = 1;
  alertsReset();
  warningChecksStart(WCC_FLIGHT_RESET);
  for (int i = 0; i < 10 && activeWarningCheck() != WCS_CHECK_CHECKLIST; i++) warningChecksRun();
  ASSERT_EQ(activeWarningCheck(), WCS_CHECK_CHECKLIST);
  warningChecksRun();
  EXPECT_EQ(activeWarningCheck(), WCS_CHECK_CHECKLIST);   // held: no viewer on the companion radio
  alertsRun(true);
  const AlertEntry* e = alertFind(ALERT_CHECK_CHECKLIST);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(e->flags & ALERT_F_ACKABLE);
  EXPECT_FALSE(e->flags & ALERT_F_CONFIRM);
  ueSend(MSG_ALERT_ACK, {ALERT_CHECK_CHECKLIST, e->gen}, 23);
  auto f = ueSent();
  bool acked = false; for (auto& x : f) if (x.type == MSG_ACK && !x.p.empty() && x.p[0] == 23) acked = true;
  EXPECT_TRUE(acked);
  for (int i = 0; i < 5; i++) warningChecksRun();
  EXPECT_NE(activeWarningCheck(), WCS_CHECK_CHECKLIST);
  alertsReset();
  simuFatfsSetPaths(TESTS_PATH, nullptr);
}

// ---- R-COMPANION-GAPS (a): custom failsafe values --------------------------------------------------------------------
TEST_F(Ue3xCompanion, failsafeValuesReadWriteAndRange)
{
  uint8_t out[4 + 72];
  g_model.failsafeChannels[2] = -300;
  ASSERT_EQ(ueTestCfgGet((uint16_t)(CFG_FS_BASE + 2), out), 6u);
  EXPECT_EQ(out[2], T_I16); EXPECT_EQ((int16_t)(out[4] | (out[5] << 8)), -300);
  auto set = [](uint8_t ch, int16_t v) { uint8_t b[2] = {(uint8_t)(v & 0xFF), (uint8_t)((uint16_t)v >> 8)}; return ueTestCfgSet((uint16_t)(CFG_FS_BASE + ch), T_I16, b, 2); };
  g_model.extendedLimits = 0;
  EXPECT_EQ(set(0, 1024), 0); EXPECT_EQ(g_model.failsafeChannels[0], 1024);
  EXPECT_EQ(set(0, -1024), 0);
  EXPECT_EQ(set(0, 1025), NACK_OUT_OF_RANGE);
  EXPECT_EQ(set(0, 1999), NACK_OUT_OF_RANGE);
  EXPECT_EQ(set(1, FAILSAFE_CHANNEL_HOLD), 0); EXPECT_EQ(g_model.failsafeChannels[1], FAILSAFE_CHANNEL_HOLD);
  EXPECT_EQ(set(1, FAILSAFE_CHANNEL_NOPULSE), 0); EXPECT_EQ(g_model.failsafeChannels[1], FAILSAFE_CHANNEL_NOPULSE);
  EXPECT_EQ(set(1, 2002), NACK_OUT_OF_RANGE);
  g_model.extendedLimits = 1;
  EXPECT_EQ(set(0, 1536), 0); EXPECT_EQ(set(0, 1537), NACK_OUT_OF_RANGE);
  g_model.extendedLimits = 0;
  EXPECT_EQ(set(MAX_OUTPUT_CHANNELS - 1, 10), 0);
  EXPECT_EQ(ueTestCfgSet((uint16_t)(CFG_FS_BASE + 0), T_U16, out, 2), NACK_BAD_TYPE);
  EXPECT_EQ(ueTestCfgGet((uint16_t)(CFG_FS_BASE + MAX_OUTPUT_CHANNELS), out), 0u);
}

TEST_F(Ue3xCompanion, failsafePageAndTheRfLinkFollowTheCustomMode)
{
  ModuleData& md = g_model.moduleData[INTERNAL_MODULE];
  md.type = MODULE_TYPE_XJT_PXX1; md.channelsStart = 0; md.channelsCount = 0;   // 8 channels
  md.failsafeMode = FAILSAFE_HOLD;
  EXPECT_EQ(ueRowCount(PAGE_FAILSAFE), 0u);
  // the RF page: the link row is the first after the page's own, hidden unless Custom
  const uint16_t rf = (uint16_t)(PAGE_MOD_BASE + INTERNAL_MODULE);
  RowDef r; char buf[16];
  uint16_t own = 0; while (ueTestPageRow(rf, own, r, buf) && r.id != (uint16_t)(CFG_FS_LINK_BASE + INTERNAL_MODULE) && own < 50) own++;
  ASSERT_TRUE(ueTestPageRow(rf, own, r, buf));
  EXPECT_EQ(r.id, (uint16_t)(CFG_FS_LINK_BASE + INTERNAL_MODULE));
  EXPECT_EQ(r.kind, ROW_LINK); EXPECT_EQ(r.target, PAGE_FAILSAFE);
  EXPECT_FALSE(r.visible);
  md.failsafeMode = FAILSAFE_CUSTOM;
  ASSERT_TRUE(ueTestPageRow(rf, own, r, buf));
  EXPECT_TRUE(r.visible);
  EXPECT_EQ(ueRowCount(PAGE_FAILSAFE), (uint16_t)sentModuleChannels(INTERNAL_MODULE));
  ASSERT_TRUE(ueTestPageRow(PAGE_FAILSAFE, 0, r, buf));
  EXPECT_EQ(r.id, CFG_FS_BASE); EXPECT_EQ(r.type, T_I16); EXPECT_STREQ(r.label, "CH1"); EXPECT_EQ(r.vmin, -1024); EXPECT_EQ(r.vmax, 1024);
  md.channelsStart = 4;   // a module from CH5: the page reaches the end of its range
  EXPECT_EQ(ueRowCount(PAGE_FAILSAFE), (uint16_t)(4 + sentModuleChannels(INTERNAL_MODULE)));
  // the mode is structural: the app re-describes the RF page when it changes
  std::vector<uint8_t> w = le16((uint16_t)(CFG_MOD_BASE | MOD_FAILSAFE)); w.push_back(T_ENUM); w.push_back(1); w.push_back(FAILSAFE_HOLD);
  ueSend(MSG_CONFIG_WRITE, w, 24);
  auto f = ueSent();
  ASSERT_FALSE(f.empty()); EXPECT_EQ(f[0].type, MSG_ACK);
  ASSERT_GE(f[0].p.size(), 2u); EXPECT_EQ(f[0].p[1], ACK_RESTRUCTURE);
}

TEST_F(Ue3xCompanion, failsafeSetAllFillsTheModuleRangeAsEdgeTxMenuDoes)
{
  ModuleData& md = g_model.moduleData[INTERNAL_MODULE];
  md.type = MODULE_TYPE_XJT_PXX1; md.channelsStart = 0; md.channelsCount = 0;   // CH1-8
  for (int i = 0; i < MAX_OUTPUT_CHANNELS; i++) { channelOutputs[i] = (int16_t)(10 * (i + 1)); g_model.failsafeChannels[i] = 77; }
  g_model.failsafeChannels[1] = FAILSAFE_CHANNEL_HOLD;
  uint8_t m = INTERNAL_MODULE;
  md.failsafeMode = FAILSAFE_HOLD;
  EXPECT_EQ(ueTestCfgSet(CFG_FS_SET_ALL, T_U8, &m, 1), NACK_OUT_OF_RANGE);   // only for a Custom module
  md.failsafeMode = FAILSAFE_CUSTOM;
  uint8_t bad = NUM_MODULES;
  EXPECT_EQ(ueTestCfgSet(CFG_FS_SET_ALL, T_U8, &bad, 1), NACK_OUT_OF_RANGE);
  std::vector<uint8_t> w = le16(CFG_FS_SET_ALL); w.push_back(T_U8); w.push_back(1); w.push_back(m);
  ueSend(MSG_CONFIG_WRITE, w, 25);
  auto f = ueSent();
  ASSERT_FALSE(f.empty()); EXPECT_EQ(f[0].type, MSG_ACK);
  EXPECT_EQ(g_model.failsafeChannels[0], 10);                      // in range: the current output
  EXPECT_EQ(g_model.failsafeChannels[1], FAILSAFE_CHANNEL_HOLD);   // Hold / No pulses are kept
  EXPECT_EQ(g_model.failsafeChannels[7], 80);
  EXPECT_EQ(g_model.failsafeChannels[8], 0);                       // outside the module's range: zeroed
}

TEST_F(Ue3xCompanion, failsafeWritesAreRefusedWhileLive)
{
  g_model.moduleData[INTERNAL_MODULE].type = MODULE_TYPE_XJT_PXX1;
  g_model.moduleData[INTERNAL_MODULE].failsafeMode = FAILSAFE_CUSTOM;
  g_model.failsafeChannels[0] = 5;
  telemetryStreaming = 1;
  std::vector<uint8_t> w = le16(CFG_FS_BASE); w.push_back(T_I16); w.push_back(2); w.push_back(100); w.push_back(0);
  ueSend(MSG_CONFIG_WRITE, w, 26);
  auto f = ueSent();
  ASSERT_EQ(f.size(), 1u); EXPECT_EQ(f[0].type, MSG_NACK); EXPECT_EQ(f[0].p[1], NACK_UNSAFE);
  EXPECT_EQ(g_model.failsafeChannels[0], 5);
  std::vector<uint8_t> a = le16(CFG_FS_SET_ALL); a.push_back(T_U8); a.push_back(1); a.push_back(INTERNAL_MODULE);
  ueSend(MSG_CONFIG_WRITE, a, 27);
  f = ueSent();
  ASSERT_EQ(f.size(), 1u); EXPECT_EQ(f[0].type, MSG_NACK); EXPECT_EQ(f[0].p[1], NACK_UNSAFE);
  // reads stay allowed
  ueSend(MSG_CONFIG_READ, le16(CFG_FS_BASE), 28);
  f = ueSent();
  ASSERT_EQ(f.size(), 1u); EXPECT_EQ(f[0].type, MSG_CONFIG_VALUE);
  telemetryStreaming = 0;
  ueSend(MSG_CONFIG_WRITE, w, 29);
  f = ueSent();
  ASSERT_EQ(f.size(), 1u); EXPECT_EQ(f[0].type, MSG_ACK);
  EXPECT_EQ(g_model.failsafeChannels[0], 100);
}

// ---- R-COMPANION-GAPS (b): RF module detail --------------------------------------------------------------------------
static const uint16_t UE_RF_INT = (uint16_t)(PAGE_MOD_BASE + INTERNAL_MODULE), UE_RF_EXT = (uint16_t)(PAGE_MOD_BASE + EXTERNAL_MODULE);
static uint16_t ueMod(uint8_t m, uint8_t sub) { return (uint16_t)(CFG_MOD_BASE | (m << 4) | sub); }
// The ModSubs (b) shows on a module's RF page, in row order.
static std::vector<uint8_t> ueModRows(uint16_t page)
{
  std::vector<uint8_t> subs; RowDef r; char buf[16];
  const uint16_t base = (uint16_t)(CFG_MOD_BASE | ((page - PAGE_MOD_BASE) << 4));
  for (uint16_t i = 0; ueTestPageRow(page, i, r, buf) && i < 60; i++)
    if (r.visible && r.kind == ROW_FIELD && (r.id & 0xFFF0) == base && (r.id & 0x0F) >= MOD_PROTO) subs.push_back(r.id & 0x0F);
  return subs;
}
static bool ueModRow(uint16_t page, uint8_t sub, RowDef& out)
{
  RowDef r; char buf[16];
  for (uint16_t i = 0; ueTestPageRow(page, i, r, buf) && i < 60; i++)
    if (r.kind == ROW_FIELD && (r.id & 0x0F) == sub && (r.id & 0xFFF0) == (uint16_t)(CFG_MOD_BASE | ((page - PAGE_MOD_BASE) << 4))) { out = r; return true; }
  return false;
}
static int32_t ueModGet(uint8_t m, uint8_t sub)   // the value, or INT32_MIN for "unknown field"
{
  uint8_t out[4 + 72]; size_t n = ueTestCfgGet(ueMod(m, sub), out);
  if (n < 5) return INT32_MIN;
  if (out[2] == T_I16) return (int16_t)(out[4] | (out[5] << 8));
  if (out[2] == T_U16) return out[4] | (out[5] << 8);
  return out[4];
}
static uint8_t ueModSet(uint8_t m, uint8_t sub, uint8_t type, int32_t v)
{
  uint8_t b[2] = {(uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF)};
  return ueTestCfgSet(ueMod(m, sub), type, b, (type == T_ENUM || type == T_BOOL) ? 1 : 2);
}
// MOD_TYPE takes an index into this build's enum_ModuleType list (the row's options)
extern const YamlIdStr enum_ModuleType[];
static uint8_t ueTypeIdx(uint8_t type) { for (uint8_t i = 0; enum_ModuleType[i].str; i++) if ((uint8_t)enum_ModuleType[i].id == type) return i; return 0xFF; }
static std::vector<uint8_t> ueWriteAck(uint16_t id, uint8_t type, std::vector<uint8_t> v, uint8_t seq)   // {type, flags/reason}
{
  std::vector<uint8_t> w = le16(id); w.push_back(type); w.push_back((uint8_t)v.size()); w.insert(w.end(), v.begin(), v.end());
  ueSend(MSG_CONFIG_WRITE, w, seq);
  auto f = ueSent();
  if (f.size() != 1) return {};
  return {f[0].type, (uint8_t)(f[0].p.size() > 1 ? f[0].p[1] : 0)};
}

TEST_F(Ue3xCompanion, rfDetailRowsFollowTheModuleTypeAsEdgeTxMenu)
{
  // absent: a model without the module (EdgeTX omits the all-zero struct) shows none of (b)'s rows, and they read "unknown"
  memset(&g_model.moduleData[EXTERNAL_MODULE], 0, sizeof(ModuleData));
  EXPECT_TRUE(ueModRows(UE_RF_EXT).empty());
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_RXNUM), INT32_MIN);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_RXNUM, T_U16, 1), NACK_UNKNOWN_FIELD);
  // XJT D16 / LR12: protocol + receiver number; D8: no receiver number
  setModuleType(INTERNAL_MODULE, MODULE_TYPE_XJT_PXX1);
  EXPECT_EQ(ueModRows(UE_RF_INT), (std::vector<uint8_t>{MOD_SUBTYPE, MOD_RXNUM}));
  g_model.moduleData[INTERNAL_MODULE].subType = MODULE_SUBTYPE_PXX1_ACCST_D8;
  EXPECT_EQ(ueModRows(UE_RF_INT), (std::vector<uint8_t>{MOD_SUBTYPE}));
  // PPM: telemetry, frame, delay, polarity
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_PPM);
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_SUBTYPE, MOD_PPM_FRAME, MOD_PPM_DELAY, MOD_PPM_POL}));
  // R9M: region, receiver number, power; R9M Lite in FCC has one fixed power: no power row
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_R9M_PXX1);
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_SUBTYPE, MOD_RXNUM, MOD_POWER}));
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_R9M_LITE_PXX1);
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_SUBTYPE, MOD_RXNUM}));
  // DSM2, SBUS, CRSF
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_DSM2);
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_SUBTYPE, MOD_RXNUM}));
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_SBUS);
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_SUBTYPE}));
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_CROSSFIRE);
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_RXNUM}));
#if defined(MULTIMODULE)
  // MULTI FrSky X: protocol, subtype, receiver number, low power, option, autobind
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_MULTIMODULE);
  getMultiModuleStatus(EXTERNAL_MODULE).invalidate();   // no module answering: the radio's own protocol table decides
  g_model.moduleData[EXTERNAL_MODULE].multi.rfProtocol = MODULE_SUBTYPE_MULTI_FRSKYX;
  EXPECT_EQ(ueModRows(UE_RF_EXT), (std::vector<uint8_t>{MOD_PROTO, MOD_SUBTYPE, MOD_RXNUM, MOD_LOWPOWER, MOD_OPTION, MOD_AUTOBIND}));
  RowDef r;
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_SUBTYPE, r));
  EXPECT_EQ(r.type, T_ENUM); ASSERT_GE(r.optCount, 1); EXPECT_STREQ(r.opts[0], "CH_16");
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_PROTO, r));
  EXPECT_EQ(r.type, T_U16); EXPECT_EQ(r.vmax, MODULE_SUBTYPE_MULTI_LAST); EXPECT_EQ(r.optCount, 0);
  // a receiver protocol: no autobind, low power is "LNA disable"
  g_model.moduleData[EXTERNAL_MODULE].multi.rfProtocol = MODULE_SUBTYPE_MULTI_FRSKYX_RX;
  for (uint8_t s : ueModRows(UE_RF_EXT)) EXPECT_NE(s, MOD_AUTOBIND);
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_LOWPOWER, r)); EXPECT_STREQ(r.label, "LNA disable");
#endif
  // the failsafe link (a) is still row 0 after the page's own, and the describe of every row fits one frame
  RowDef r0; char buf[16]; uint16_t i = 0;
  while (ueTestPageRow(UE_RF_EXT, i, r0, buf) && r0.id != (uint16_t)(CFG_FS_LINK_BASE + EXTERNAL_MODULE) && i < 50) i++;
  EXPECT_EQ(r0.id, (uint16_t)(CFG_FS_LINK_BASE + EXTERNAL_MODULE));
  EXPECT_EQ(ueRowCount(UE_RF_EXT), i + 11);   // the link + (b)'s ten rows, always answered (hidden when not shown)
}

TEST_F(Ue3xCompanion, rfTypeChangeGivesTheNewTypesDefaultsAsTheMenu)
{
  ModuleData& md = g_model.moduleData[EXTERNAL_MODULE];
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_R9M_PXX1);
  md.subType = MODULE_SUBTYPE_R9M_AUPLUS; md.failsafeMode = FAILSAFE_CUSTOM; md.pxx.power = 3;
  uint8_t ppm = ueTypeIdx(MODULE_TYPE_PPM); ASSERT_NE(ppm, 0xFF);
  EXPECT_EQ(ueWriteAck(ueMod(EXTERNAL_MODULE, MOD_TYPE), T_ENUM, {ppm}, 31), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(md.type, MODULE_TYPE_PPM);
  EXPECT_EQ(md.subType, 0);                         // setModuleType clears the old type's settings
  EXPECT_EQ(md.failsafeMode, FAILSAFE_NOT_SET);
  EXPECT_EQ(md.ppm.frameLength, 4 * std::max<int>(0, md.channelsCount));   // and sets the PPM frame for its channels
  // the same type again changes nothing
  md.ppm.delay = 3;
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_TYPE, T_ENUM, ppm), 0);
  EXPECT_EQ(md.ppm.delay, 3);
  // PPM: a channel count change sets the default frame, as the menu
  uint8_t b[2] = {12, 0};
  EXPECT_EQ(ueTestCfgSet(ueMod(EXTERNAL_MODULE, MOD_CHANNELS), T_U16, b, 2), 0);
  EXPECT_EQ(md.ppm.frameLength, 16);
}

TEST_F(Ue3xCompanion, rfSubtypeAndReceiverNumberAsTheMenu)
{
  ModuleData& md = g_model.moduleData[INTERNAL_MODULE];
  setModuleType(INTERNAL_MODULE, MODULE_TYPE_XJT_PXX1);
  md.channelsStart = 4; md.channelsCount = 0;
  EXPECT_EQ(ueModGet(INTERNAL_MODULE, MOD_SUBTYPE), MODULE_SUBTYPE_PXX1_ACCST_D16);
  EXPECT_EQ(ueWriteAck(ueMod(INTERNAL_MODULE, MOD_SUBTYPE), T_ENUM, {MODULE_SUBTYPE_PXX1_ACCST_LR12}, 32),
            (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(md.subType, MODULE_SUBTYPE_PXX1_ACCST_LR12);
  EXPECT_EQ(md.channelsStart, 0);                                  // channels from 1, the protocol's default count
  EXPECT_EQ(md.channelsCount, defaultModuleChannels_M8(INTERNAL_MODULE));
  EXPECT_EQ(ueModSet(INTERNAL_MODULE, MOD_SUBTYPE, T_ENUM, 3), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueModSet(INTERNAL_MODULE, MOD_SUBTYPE, T_U16, 0), NACK_BAD_TYPE);
  // receiver number 0..63, mirrored into the model list's header
  EXPECT_EQ(ueModSet(INTERNAL_MODULE, MOD_RXNUM, T_U16, 17), 0);
  EXPECT_EQ(g_model.header.modelId[INTERNAL_MODULE], 17);
  EXPECT_EQ(ueModGet(INTERNAL_MODULE, MOD_RXNUM), 17);
#if !defined(STORAGE_MODELSLIST)
  EXPECT_EQ(modelHeaders[g_eeGeneral.currModel].modelId[INTERNAL_MODULE], 17);
#endif
  EXPECT_EQ(ueModSet(INTERNAL_MODULE, MOD_RXNUM, T_U16, getMaxRxNum(INTERNAL_MODULE) + 1), NACK_OUT_OF_RANGE);
  EXPECT_FALSE(ueTestWriteIsStructural(ueMod(INTERNAL_MODULE, MOD_RXNUM)));
  // R9M: a region change resets the power; power is structural (it can move the channel range)
  ModuleData& ex = g_model.moduleData[EXTERNAL_MODULE];
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_R9M_PXX1);
  ex.subType = MODULE_SUBTYPE_R9M_FCC;
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_POWER, T_ENUM, 3), 0);
  EXPECT_EQ(ex.pxx.power, 3);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_POWER, T_ENUM, 4), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_SUBTYPE, T_ENUM, MODULE_SUBTYPE_R9M_EU), 0);
  EXPECT_EQ(ex.pxx.power, 0);
  ex.channelsStart = 3;
  EXPECT_EQ(ueWriteAck(ueMod(EXTERNAL_MODULE, MOD_POWER), T_ENUM, {1}, 33), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(ex.channelsStart, 0);   // EU-LBT: a power change starts at channel 1, as the menu
  EXPECT_LE(ex.channelsCount, maxModuleChannels_M8(EXTERNAL_MODULE));
}

TEST_F(Ue3xCompanion, rfPpmSettingsInMicroseconds)
{
  ModuleData& md = g_model.moduleData[EXTERNAL_MODULE];
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_PPM);
  md.ppm.frameLength = 0; md.ppm.delay = 0; md.ppm.pulsePol = 0;
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_PPM_FRAME), 22500);
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_PPM_DELAY), 300);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_FRAME, T_U16, 30000), 0); EXPECT_EQ(md.ppm.frameLength, 15);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_FRAME, T_U16, 30100), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_FRAME, T_U16, 12000), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_DELAY, T_U16, 100), 0); EXPECT_EQ(md.ppm.delay, -4);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_DELAY, T_U16, 850), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_POL, T_ENUM, 1), 0); EXPECT_EQ(md.ppm.pulsePol, 1);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_POL, T_ENUM, 2), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_SUBTYPE, T_ENUM, PPM_PROTO_TLM_SPORT), 0); EXPECT_EQ(md.subType, PPM_PROTO_TLM_SPORT);
  // not a PPM module: the PPM fields are not there
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_DSM2);
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_PPM_FRAME), INT32_MIN);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PPM_FRAME, T_U16, 22500), NACK_UNKNOWN_FIELD);
}

#if defined(MULTIMODULE)
TEST_F(Ue3xCompanion, rfMultiProtocolSubtypeAndOptionsAsTheMenu)
{
  ModuleData& md = g_model.moduleData[EXTERNAL_MODULE];
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_MULTIMODULE);
  getMultiModuleStatus(EXTERNAL_MODULE).invalidate();   // no module answering: the radio's own protocol table decides
  md.multi.rfProtocol = MODULE_SUBTYPE_MULTI_FRSKYX; md.subType = 2; md.multi.optionValue = 9; md.multi.lowPowerMode = 1;
  md.failsafeMode = FAILSAFE_CUSTOM; g_model.header.modelId[EXTERNAL_MODULE] = 4;
  // a protocol change: subtype 0 and the protocol's options reset (resetMultiProtocolsOptions), restructure
  EXPECT_EQ(ueWriteAck(ueMod(EXTERNAL_MODULE, MOD_PROTO), T_U16, le16(MODULE_SUBTYPE_MULTI_DSM2), 34),
            (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(md.multi.rfProtocol, MODULE_SUBTYPE_MULTI_DSM2);
  EXPECT_EQ(md.subType, 0); EXPECT_EQ(md.multi.optionValue, 0); EXPECT_EQ(md.multi.lowPowerMode, 0);
  EXPECT_EQ(md.multi.autoBindMode, 1);   // DSM2's default
  EXPECT_EQ(md.failsafeMode, FAILSAFE_NOT_SET); EXPECT_EQ(g_model.header.modelId[EXTERNAL_MODULE], 0);
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_PROTO), MODULE_SUBTYPE_MULTI_DSM2);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PROTO, T_U16, MODULE_SUBTYPE_MULTI_CONFIG), NACK_OUT_OF_RANGE);   // not selectable
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PROTO, T_U16, MODULE_SUBTYPE_MULTI_LAST + 1), NACK_OUT_OF_RANGE);
  // DSM2: the option is a check box on bit 0, the autobind row is the servo rate (bit 1); the other bits are kept
  RowDef r;
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_OPTION, r)); EXPECT_EQ(r.type, T_BOOL);
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_AUTOBIND, r)); EXPECT_EQ(r.type, T_ENUM); EXPECT_STREQ(r.label, "Servo rate");
  md.multi.optionValue = 0x04;   // DSM clone bit
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_OPTION, T_BOOL, 1), 0);  EXPECT_EQ(md.multi.optionValue, 0x05);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_AUTOBIND, T_ENUM, 1), 0); EXPECT_EQ(md.multi.optionValue, 0x07);
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_AUTOBIND), 1);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_AUTOBIND, T_BOOL, 1), NACK_BAD_TYPE);
  // a subtype change resets the options too
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_SUBTYPE, T_ENUM, 2), 0);
  EXPECT_EQ(md.subType, 2); EXPECT_EQ(md.multi.optionValue, 0);
  // FrSky X: autobind is a check box, the option a signed number (RF tune)
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PROTO, T_U16, MODULE_SUBTYPE_MULTI_FRSKYX), 0);
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_AUTOBIND, r)); EXPECT_EQ(r.type, T_BOOL);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_AUTOBIND, T_BOOL, 1), 0); EXPECT_EQ(md.multi.autoBindMode, 1);
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_OPTION, r)); EXPECT_EQ(r.type, T_I16); EXPECT_EQ(r.vmin, -128); EXPECT_EQ(r.vmax, 127);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_OPTION, T_I16, -20), 0); EXPECT_EQ(md.multi.optionValue, -20);
  EXPECT_EQ(ueModGet(EXTERNAL_MODULE, MOD_OPTION), -20);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_LOWPOWER, T_BOOL, 1), 0); EXPECT_EQ(md.multi.lowPowerMode, 1);
  // AFHDS2A: the option is the servo rate in Hz, 50 + 5 * value
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_PROTO, T_U16, MODULE_SUBTYPE_MULTI_FS_AFHDS2A), 0);
  ASSERT_TRUE(ueModRow(UE_RF_EXT, MOD_OPTION, r)); EXPECT_EQ(r.type, T_I16); EXPECT_EQ(r.vmin, 50); EXPECT_EQ(r.vmax, 400);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_OPTION, T_I16, 100), 0); EXPECT_EQ(md.multi.optionValue, 10);
  EXPECT_EQ(ueModSet(EXTERNAL_MODULE, MOD_OPTION, T_I16, 102), NACK_OUT_OF_RANGE);
  EXPECT_TRUE(ueTestWriteIsStructural(ueMod(EXTERNAL_MODULE, MOD_SUBTYPE)));
  EXPECT_FALSE(ueTestWriteIsStructural(ueMod(EXTERNAL_MODULE, MOD_OPTION)));
}
#endif

TEST_F(Ue3xCompanion, rfDetailWritesAreRefusedWhileLive)
{
  setModuleType(INTERNAL_MODULE, MODULE_TYPE_XJT_PXX1);
  g_model.header.modelId[INTERNAL_MODULE] = 2;
  telemetryStreaming = 1;
  EXPECT_EQ(ueWriteAck(ueMod(INTERNAL_MODULE, MOD_RXNUM), T_U16, le16(9), 35), (std::vector<uint8_t>{MSG_NACK, NACK_UNSAFE}));
  EXPECT_EQ(ueWriteAck(ueMod(INTERNAL_MODULE, MOD_SUBTYPE), T_ENUM, {2}, 36), (std::vector<uint8_t>{MSG_NACK, NACK_UNSAFE}));
  EXPECT_EQ(g_model.header.modelId[INTERNAL_MODULE], 2);
  EXPECT_EQ(g_model.moduleData[INTERNAL_MODULE].subType, 0);
  ueSend(MSG_CONFIG_READ, le16(ueMod(INTERNAL_MODULE, MOD_RXNUM)), 37);   // reads stay allowed
  auto f = ueSent();
  ASSERT_EQ(f.size(), 1u); EXPECT_EQ(f[0].type, MSG_CONFIG_VALUE);
  telemetryStreaming = 0;
  EXPECT_EQ(ueWriteAck(ueMod(INTERNAL_MODULE, MOD_RXNUM), T_U16, le16(9), 38), (std::vector<uint8_t>{MSG_ACK, 0}));
  EXPECT_EQ(g_model.header.modelId[INTERNAL_MODULE], 9);
}

// Q1 + plan §8: a live save of the active model keeps the radio's receiver number too
TEST_F(Ue3xCompanion, liveSaveKeepsTheRadioReceiverNumber)
{
  char tmpDir[] = "/tmp/ue3x_pushrx_XXXXXX";
  ASSERT_NE(mkdtemp(tmpDir), nullptr);
  std::string models = std::string(tmpDir) + "/MODELS";
  mkdir(models.c_str(), 0755);
  simuFatfsSetPaths(tmpDir, nullptr);
#if defined(STORAGE_MODELSLIST)
  strncpy(g_eeGeneral.currModelFilename, "model01.yml", sizeof(g_eeGeneral.currModelFilename));
#else
  g_eeGeneral.currModel = 1;
#endif
  setModuleType(INTERNAL_MODULE, MODULE_TYPE_XJT_PXX1);
  g_model.header.modelId[INTERNAL_MODULE] = 3;
  ASSERT_EQ(writeModelYaml("model01.yml"), nullptr);
  const ModelData radio = g_model;
  g_model.header.modelId[INTERNAL_MODULE] = 7;   // the app's file: only the receiver number differs
  ASSERT_EQ(writeModelYaml("variant.yml"), nullptr);
  std::vector<uint8_t> file = ueFile(models + "/variant.yml");
  ASSERT_FALSE(file.empty());
  g_model = radio;
  telemetryStreaming = 1;
  EXPECT_EQ(uePush(file, "model01.yml"), (std::vector<uint8_t>{0x34, 0x12, 0, 0, PUSH_ACK_KEPT_RF}));
  EXPECT_EQ(g_model.header.modelId[INTERNAL_MODULE], 3);
  telemetryStreaming = 0;   // not live: the file's number stands
  EXPECT_EQ(uePush(file, "model01.yml"), (std::vector<uint8_t>{0x34, 0x12, 0}));
  EXPECT_EQ(g_model.header.modelId[INTERNAL_MODULE], 7);
  simuFatfsSetPaths(TESTS_PATH, nullptr);
}

// ---- R-COMPANION-GAPS (c): telemetry sensors ---------------------------------------------------------------------------
static uint16_t ueTe(uint8_t i, uint8_t sub) { return (uint16_t)(CFG_TELEM_BASE + i * ITEM_STRIDE + sub); }
// The TeSubs a sensor's page shows, in row order (the companion's Label / Unit / Precision, then (c)'s).
static std::vector<uint8_t> ueTeRows(uint8_t i)
{
  std::vector<uint8_t> subs; RowDef r; char buf[16];
  for (uint16_t k = 0; ueTestPageRow((uint16_t)(PAGE_TELEM_BASE + i), k, r, buf) && k < 40; k++)
    if (r.visible && r.kind == ROW_FIELD) subs.push_back((uint8_t)((r.id - CFG_TELEM_BASE) % ITEM_STRIDE));
  return subs;
}
static std::string ueTeLabel(uint8_t i, uint8_t sub)
{
  RowDef r; char buf[16];
  for (uint16_t k = 0; ueTestPageRow((uint16_t)(PAGE_TELEM_BASE + i), k, r, buf) && k < 40; k++)
    if (r.kind == ROW_FIELD && r.id == ueTe(i, sub)) return r.label;
  return "";
}
static int32_t ueTeGet(uint8_t i, uint8_t sub)   // the value, or INT32_MIN for "unknown field"
{
  uint8_t out[4 + 72]; size_t n = ueTestCfgGet(ueTe(i, sub), out);
  if (n < 5) return INT32_MIN;
  if (out[2] == T_I16) return (int16_t)(out[4] | (out[5] << 8));
  if (out[2] == T_U16) return out[4] | (out[5] << 8);
  return out[4];
}
static uint8_t ueTeSet(uint8_t i, uint8_t sub, uint8_t type, int32_t v)
{
  uint8_t b[2] = {(uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF)};
  return ueTestCfgSet(ueTe(i, sub), type, b, (type == T_ENUM || type == T_BOOL) ? 1 : 2);
}
static std::vector<uint8_t> ueListOp(uint16_t index, uint8_t op, uint16_t arg, uint8_t seq)   // {type, flags/reason}
{
  std::vector<uint8_t> p = le16(CFG_TELEM_BASE);
  auto ix = le16(index); p.insert(p.end(), ix.begin(), ix.end()); p.push_back(op);
  auto a = le16(arg); p.insert(p.end(), a.begin(), a.end());
  ueSend(MSG_LIST_OP, p, seq);
  auto f = ueSent();
  if (f.size() != 1) return {};
  return {f[0].type, (uint8_t)(f[0].p.size() > 1 ? f[0].p[1] : 0)};
}
static std::vector<uint8_t> ueSubs(std::initializer_list<uint8_t> s) { return std::vector<uint8_t>(s); }

TEST_F(Ue3xCompanion, sensorRowsFollowTypeFormulaAndUnitAsEdgeTxEditor)
{
  // an empty slot (EdgeTX omits the all-zero sensor): custom, unit raw
  EXPECT_EQ(ueTeRows(5), ueSubs({TE_LABEL, TE_UNIT, TE_PREC, TE_TYPE, TE_ID, TE_INSTANCE, TE_PARAM1, TE_PARAM2, TE_AUTOOFFSET,
                                 TE_ONLYPOS, TE_FILTER, TE_LOGS}));
  g_model.telemetrySensors[0].init("RxBt", UNIT_VOLTS, 2);
  EXPECT_EQ(ueTeLabel(0, TE_PARAM1), "Ratio");
  EXPECT_EQ(ueTeLabel(0, TE_PARAM2), "Offset");
  EXPECT_EQ(ueTeGet(0, TE_FORMULA), INT32_MIN);   // a custom sensor has no formula
  // RPM: Blades / Multiplier, no auto offset
  g_model.telemetrySensors[1].init("RPM", UNIT_RPMS, 0);
  EXPECT_EQ(ueTeLabel(1, TE_PARAM1), "Blades");
  EXPECT_EQ(ueTeLabel(1, TE_PARAM2), "Multiplier");
  EXPECT_EQ(ueTeGet(1, TE_AUTOOFFSET), INT32_MIN);
  // GPS (a virtual unit): no unit, ratio, offset or checkboxes
  g_model.telemetrySensors[2].init("GPS", UNIT_GPS, 0);
  EXPECT_EQ(ueTeRows(2), ueSubs({TE_LABEL, TE_TYPE, TE_ID, TE_INSTANCE, TE_LOGS}));
  // to Calculated through the app: formula, Source 1-4, persistent; the write is structural
  EXPECT_TRUE(ueTestWriteIsStructural(ueTe(0, TE_TYPE)));
  EXPECT_TRUE(ueTestWriteIsStructural(ueTe(0, TE_FORMULA)));
  EXPECT_TRUE(ueTestWriteIsStructural(ueTe(0, TE_UNIT)));
  EXPECT_FALSE(ueTestWriteIsStructural(ueTe(0, TE_ID)));
  EXPECT_EQ(ueWriteAck(ueTe(0, TE_TYPE), T_ENUM, {TELEM_TYPE_CALCULATED}, 50), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(ueTeRows(0), ueSubs({TE_LABEL, TE_UNIT, TE_PREC, TE_TYPE, TE_FORMULA, TE_PARAM1, TE_PARAM2, TE_PARAM3, TE_PARAM4,
                                 TE_AUTOOFFSET, TE_ONLYPOS, TE_FILTER, TE_PERSISTENT, TE_LOGS}));
  EXPECT_EQ(ueTeLabel(0, TE_PARAM3), "Source 3");
  // Cell: the formula sets V / 0.01 as the menu does; Cells sensor + cell index; no unit or precision row
  EXPECT_EQ(ueTeSet(0, TE_FORMULA, T_ENUM, TELEM_FORMULA_CELL), 0);
  EXPECT_EQ(g_model.telemetrySensors[0].unit, UNIT_VOLTS);
  EXPECT_EQ(g_model.telemetrySensors[0].prec, 2);
  EXPECT_EQ(ueTeLabel(0, TE_PARAM1), "Cells sensor");
  EXPECT_EQ(ueTeLabel(0, TE_PARAM2), "Cell index");
  EXPECT_EQ(ueTeRows(0), ueSubs({TE_LABEL, TE_TYPE, TE_FORMULA, TE_PARAM1, TE_PARAM2, TE_PERSISTENT, TE_LOGS}));   // no precision: not configurable (isPrecConfigurable)
  // Consumption: mAh, Current sensor only
  EXPECT_EQ(ueTeSet(0, TE_FORMULA, T_ENUM, TELEM_FORMULA_CONSUMPTION), 0);
  EXPECT_EQ(g_model.telemetrySensors[0].unit, UNIT_MAH);
  EXPECT_EQ(ueTeLabel(0, TE_PARAM1), "Current sensor");
  EXPECT_EQ(ueTeGet(0, TE_PARAM2), INT32_MIN);
}

TEST_F(Ue3xCompanion, sensorWritesDoWhatTheEditorDoes)
{
  TelemetrySensor& s = g_model.telemetrySensors[0];
  s.init("A2", UNIT_VOLTS, 1);
  s.instance = 0xE0 | 3;   // rx index bits + physical id 3
  EXPECT_EQ(ueTeGet(0, TE_INSTANCE), 3);
  EXPECT_EQ(ueTeSet(0, TE_INSTANCE, T_U16, 0x1B), 0);
  EXPECT_EQ(s.instance, 0xE0 | 0x1B);   // only the physical id changes (:108)
  EXPECT_EQ(ueTeSet(0, TE_INSTANCE, T_U16, 0x1C), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueTeSet(0, TE_ID, T_U16, 0xF104), 0);   EXPECT_EQ(s.id, 0xF104);
  EXPECT_EQ(ueTeSet(0, TE_PARAM1, T_U16, 132), 0);  EXPECT_EQ(s.custom.ratio, 132);
  EXPECT_EQ(ueTeSet(0, TE_PARAM2, T_I16, -25), 0);  EXPECT_EQ(s.custom.offset, -25);
  EXPECT_EQ(ueTeGet(0, TE_PARAM2), -25);
  EXPECT_EQ(ueTeSet(0, TE_PARAM1, T_U16, 30001), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueTeSet(0, TE_PARAM1, T_I16, 1), NACK_BAD_TYPE);
  EXPECT_EQ(ueTeSet(0, TE_AUTOOFFSET, T_BOOL, 1), 0); EXPECT_EQ(s.autoOffset, 1);
  EXPECT_EQ(ueTeSet(0, TE_FILTER, T_BOOL, 1), 0);     EXPECT_EQ(s.filter, 1);
  EXPECT_EQ(ueTeSet(0, TE_ONLYPOS, T_BOOL, 1), 0);    EXPECT_EQ(s.onlyPositive, 1);
  EXPECT_EQ(ueTeSet(0, TE_LOGS, T_BOOL, 0), 0);       EXPECT_EQ(s.logs, 0);
  EXPECT_EQ(ueTeSet(0, TE_PERSISTENT, T_BOOL, 1), NACK_UNKNOWN_FIELD);   // a custom sensor shows no Persistent
  // to Calculated: instance, the parameters, auto offset and filter cleared (:86)
  EXPECT_EQ(ueTeSet(0, TE_TYPE, T_ENUM, TELEM_TYPE_CALCULATED), 0);
  EXPECT_EQ(s.instance, 0); EXPECT_EQ(s.param, 0u); EXPECT_EQ(s.autoOffset, 0); EXPECT_EQ(s.filter, 0);
  EXPECT_EQ(s.onlyPositive, 1);   // kept, as the menu keeps it
  EXPECT_EQ(ueTeSet(0, TE_ID, T_U16, 1), NACK_UNKNOWN_FIELD);   // the union now holds the formula, not an id
  // sources: an existing sensor, its negative, a GVar (GVars on), never an empty slot
  g_model.telemetrySensors[3].init("Curr", UNIT_AMPS, 1);
  EXPECT_EQ(ueTeSet(0, TE_PARAM1, T_I16, 4), 0);   EXPECT_EQ(s.calc.sources[0], 4);
  EXPECT_EQ(ueTeSet(0, TE_PARAM2, T_I16, -4), 0);  EXPECT_EQ(s.calc.sources[1], -4);
  EXPECT_EQ(ueTeSet(0, TE_PARAM3, T_I16, 6), NACK_OUT_OF_RANGE);   // slot 5 is empty
  EXPECT_EQ(ueTeGet(0, TE_PARAM2), -4);
#if defined(GVARS)
  EXPECT_EQ(ueTeSet(0, TE_PARAM4, T_I16, -(TELEM_CALC_SRC_GV1 + 2)), 0);
  EXPECT_EQ(s.calc.sources[3], -(TELEM_CALC_SRC_GV1 + 2));
#endif
  // the Consumption formula's Current sensor: only a sensor in A (isCurrentSensor)
  EXPECT_EQ(ueTeSet(0, TE_FORMULA, T_ENUM, TELEM_FORMULA_CONSUMPTION), 0);
  EXPECT_EQ(s.param, 0u);   // :126
  g_model.telemetrySensors[1].init("RxBt", UNIT_VOLTS, 2);
  EXPECT_EQ(ueTeSet(0, TE_PARAM1, T_I16, 2), NACK_OUT_OF_RANGE);
  EXPECT_EQ(ueTeSet(0, TE_PARAM1, T_I16, 4), 0);  EXPECT_EQ(s.consumption.source, 4);
  // persistent off clears the kept value (:368)
  EXPECT_EQ(ueTeSet(0, TE_PERSISTENT, T_BOOL, 1), 0);
  s.persistentValue = 1234;
  EXPECT_EQ(ueTeSet(0, TE_PERSISTENT, T_BOOL, 0), 0);  EXPECT_EQ(s.persistentValue, 0);
  // a unit / precision change starts the value afresh (:196, :205)
  telemetryItems[3].value = 77;
  EXPECT_EQ(ueTeSet(3, TE_PREC, T_ENUM, 2), 0);
  EXPECT_EQ(telemetryItems[3].value, 0);
}

TEST_F(Ue3xCompanion, sensorListOpsAsEdgeTxMenu)
{
  // New sensor: the first free slot, named so it is listed
  EXPECT_EQ(ueListOp(0, LIST_APPEND, 0, 60), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_TRUE(g_model.telemetrySensors[0].isAvailable());
  EXPECT_EQ(std::string(g_model.telemetrySensors[0].label, 4), "0000");
  EXPECT_EQ(g_model.telemetrySensors[0].type, TELEM_TYPE_CUSTOM);
  EXPECT_EQ(g_model.telemetrySensors[0].logs, 1);
  EXPECT_EQ(ueListOp(0, LIST_APPEND, 1, 61), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(std::string(g_model.telemetrySensors[1].label, 4), "Calc");
  EXPECT_EQ(g_model.telemetrySensors[1].type, TELEM_TYPE_CALCULATED);
  EXPECT_EQ(ueListOp(0, LIST_APPEND, 2, 62), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
  // Copy: the first free slot, the live value with it
  g_model.telemetrySensors[0].id = 0xF104; telemetryItems[0].value = 42;
  EXPECT_EQ(ueListOp(0, LIST_COPY, 0, 63), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(g_model.telemetrySensors[2].id, 0xF104);
  EXPECT_EQ(telemetryItems[2].value, 42);
  EXPECT_EQ(ueListOp(7, LIST_COPY, 0, 64), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));   // nothing to copy
  // Delete: that slot only, the others keep theirs (slots never move)
  EXPECT_EQ(ueListOp(1, LIST_DELETE, 0, 65), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_FALSE(g_model.telemetrySensors[1].isAvailable());
  EXPECT_EQ(g_model.telemetrySensors[2].id, 0xF104);
  EXPECT_EQ(ueListOp(0, LIST_APPEND, 0, 66), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));   // fills the hole
  EXPECT_TRUE(g_model.telemetrySensors[1].isAvailable());
  EXPECT_EQ(ueListOp(0, LIST_INSERT, 0, 67), (std::vector<uint8_t>{MSG_NACK, NACK_BAD_TYPE}));
  // full: "telemetry full" (and discovery stops, as the menu stops it)
  for (uint8_t k = 0; k < MAX_TELEMETRY_SENSORS; k++) if (!g_model.telemetrySensors[k].isAvailable()) g_model.telemetrySensors[k].init("X");
  allowNewSensors = true;
  EXPECT_EQ(ueListOp(0, LIST_APPEND, 0, 68), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
  EXPECT_FALSE(allowNewSensors);
  EXPECT_EQ(ueListOp(0, LIST_COPY, 0, 69), (std::vector<uint8_t>{MSG_NACK, NACK_OUT_OF_RANGE}));
  // Delete all
  EXPECT_EQ(ueListOp(0, LIST_DELETE_ALL, 0, 70), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  for (uint8_t k = 0; k < MAX_TELEMETRY_SENSORS; k++) EXPECT_FALSE(g_model.telemetrySensors[k].isAvailable()) << (int)k;
  // allowed while live, as in EdgeTX
  telemetryStreaming = 1;
  EXPECT_EQ(ueListOp(0, LIST_APPEND, 0, 71), (std::vector<uint8_t>{MSG_ACK, ACK_RESTRUCTURE}));
  EXPECT_EQ(ueWriteAck(ueTe(0, TE_ID), T_U16, le16(0x0210), 72), (std::vector<uint8_t>{MSG_ACK, 0}));
  EXPECT_EQ(g_model.telemetrySensors[0].id, 0x0210);
}

TEST_F(Ue3xCompanion, sensorListShowsUsedSlotsToAnAppWithSensorOps)
{
  g_model.telemetrySensors[0].init("RxBt"); g_model.telemetrySensors[4].init("Curr");
  auto shown = [] { std::vector<uint16_t> t; RowDef r; char buf[16];
    for (uint16_t k = 0; ueTestPageRow(PAGE_TELEM, k, r, buf) && k < 200; k++) if (r.visible) t.push_back(r.target); return t; };
  EXPECT_EQ(shown().size(), (size_t)MAX_TELEMETRY_SENSORS);   // an older app (no CAP_SENSOR_OPS): every slot, as before
  ueSend(MSG_HELLO, {PROTO_VERSION, 0, 0, 0, 0, ROLE_PHONE, (uint8_t)CAP_STRUCTURED, 0, 0, (uint8_t)(CAP_SENSOR_OPS >> 24)});
  auto f = ueSent();
  ASSERT_FALSE(f.empty());
  EXPECT_EQ(f[0].type, MSG_HELLO_ACK);
  ASSERT_GE(f[0].p.size(), 10u);
  EXPECT_TRUE(f[0].p[9] & (CAP_SENSOR_OPS >> 24));   // the radio says it takes the sensor list ops
  EXPECT_EQ(shown(), (std::vector<uint16_t>{PAGE_TELEM_BASE, PAGE_TELEM_BASE + 4}));
}

// R4 hook (LIFECYCLE-REVIEW-2026-12-10): RADIO_INFO v2 carries a 7th identity string, the last watchdog reset for the
// app's Diag. Empty when this boot follows none; the first six keep their place for apps before 1.8.2.
TEST_F(Ue3xCompanion, radioInfoCarriesTheResetRecordAsASeventhString)
{
  ueSend(MSG_GET_RADIO_INFO, {});
  std::vector<UeFrame> out = ueSent();
  const UeFrame* ri = nullptr;
  for (auto& f : out) if (f.type == MSG_RADIO_INFO) ri = &f;
  ASSERT_NE(ri, nullptr);
  const std::vector<uint8_t>& p = ri->p;
  size_t o = 0;
  ASSERT_EQ(p[o++], 2);           // ver
  o += 1 + p[o];                  // uid
  uint8_t n = p[o++];
  for (uint8_t i = 0; i < n; i++) { o++; o += 1 + p[o]; }   // SF list
  ASSERT_LT(o, p.size());
  uint8_t nf = p[o++];
  ASSERT_EQ(nf, 7);
  std::vector<std::string> f;
  for (uint8_t i = 0; i < nf; i++) { uint8_t l = p[o++]; f.emplace_back((const char*)&p[o], l); o += l; }
  EXPECT_EQ(o, p.size());
  EXPECT_EQ(f[0].rfind("ultraedge-", 0), 0u);
  EXPECT_EQ(f[6], "");            // the simulator boot follows no watchdog reset
}

#endif  // USB_COMPANION
