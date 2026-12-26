#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "../../Software/src/battery/CMFA-EV-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"

#include "Arduino.h"

// TX frame capture injected by the emulated CAN layer (see emul/can.cpp).
void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

// Runs the real integration against two simulated controllers answering
// single-frame UDS: the LBC (0x79B -> 0x7BB) and LBC2 (0x796 -> 0x7B6).

namespace {

constexpr uint32_t LBC_REQ = 0x79B;
constexpr uint32_t LBC_RSP = 0x7BB;
constexpr uint32_t LBC2_REQ = 0x796;
constexpr uint32_t LBC2_RSP = 0x7B6;

using Request = std::pair<uint32_t, uint8_t>;  // CAN ID, SID

CAN_frame frame(uint32_t id, const std::vector<uint8_t>& bytes) {
  CAN_frame f = {};
  f.ID = id;
  f.DLC = bytes.size();
  for (size_t i = 0; i < bytes.size(); i++) {
    f.data.u8[i] = bytes[i];
  }
  return f;
}

CAN_frame single_frame(uint32_t id, const std::vector<uint8_t>& msg) {
  std::vector<uint8_t> bytes = {static_cast<uint8_t>(msg.size())};
  bytes.insert(bytes.end(), msg.begin(), msg.end());
  bytes.resize(8, 0xAA);
  return frame(id, bytes);
}

class CmfaEvBatteryTest : public ::testing::Test {
 protected:
  void SetUp() override { start(1000); }
  void TearDown() override { delete battery; }

  void start(uint64_t at) {
    delete battery;
    clear_transmitted_frames();
    cursor = 0;
    requests.clear();
    datalayer = DataLayer();
    now = at;
    set_millis64(now);
    battery = new CmfaEvBattery();
    battery->setup();
  }

  std::vector<uint8_t> respond(bool lbc2, const uint8_t* req) {
    if (lbc2 && !lbc2_present) {
      return {};
    }
    switch (req[1]) {
      case 0x22: {
        const uint16_t did = (req[2] << 8) | req[3];
        if (did == 0x91C1 || did == 0x9261) {  // Pack times, minutes
          return {0x62, req[2], req[3], 0x1B, 0xB6, 0xFF};
        }
        if (did == 0x9001) {  // Average SOC, from UDS_dump_1.txt
          return {0x62, req[2], req[3], 0x84};
        }
        if (did == 0x91B9) {  // Min/max cell SOC, from UDS_dump_1.txt
          return {0x62, req[2], req[3], 0x19, 0xB7};
        }
        if (did == 0x91BA) {
          return {0x62, req[2], req[3], 0x1B, 0x67};
        }
        if (did == 0x9216) {
          return {0x62, req[2], req[3], 0x0B};
        }
        return {0x62, req[2], req[3], 0x00, 0x00};
      }
      case 0x19:
        if (lbc2) {
          return {0x59, 0x02, 0xFF, 0x1B, 0x26, 0x00, 0x08};
        }
        return {0x59, 0x02, 0xFF, 0x1B, 0x03, 0x01, 0x09};
      case 0x10:
        return {0x50, 0x03, 0x00, 0x32, 0x01, 0xF4};
      case 0x14:
        return {0x54};
      default:
        return {0x7F, req[1], 0x11};
    }
  }

  // Runs the battery for `ms` in 10ms steps, answering its UDS requests.
  void run(uint64_t ms) {
    for (const uint64_t end = now + ms; now < end; now += 10) {
      set_millis64(now);
      battery->transmit_can(millis());
      while (cursor < get_transmitted_frames().size()) {
        const CAN_frame f = get_transmitted_frames()[cursor++];
        if (f.ID == 0x3D4) {
          times_sent.push_back((f.data.u8[3] << 16) | (f.data.u8[4] << 8) | f.data.u8[5]);
        }
        if (f.ID != LBC_REQ && f.ID != LBC2_REQ) {
          continue;
        }
        const bool lbc2 = (f.ID == LBC2_REQ);
        requests.push_back({f.ID, f.data.u8[1]});
        const std::vector<uint8_t> rsp = respond(lbc2, f.data.u8);
        if (!rsp.empty()) {
          battery->handle_incoming_can_frame(single_frame(lbc2 ? LBC2_RSP : LBC_RSP, rsp));
        }
      }
    }
  }

  // Requests in order, without the PID scan.
  std::vector<Request> diag_requests() const {
    std::vector<Request> out;
    for (const Request& r : requests) {
      if (r.second != 0x22) {
        out.push_back(r);
      }
    }
    return out;
  }

  bool info_contains(const char* text) {
    return std::string(battery->get_uds_info_html().c_str()).find(text) != std::string::npos;
  }

  CmfaEvBattery* battery = nullptr;
  uint64_t now = 0;
  bool lbc2_present = true;
  size_t cursor = 0;
  std::vector<Request> requests;
  std::vector<uint32_t> times_sent;
};

TEST_F(CmfaEvBatteryTest, DecodesFaultSeverity) {
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0x54, 0x44), 0);
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0x58, 0x44), 1);
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0x64, 0x44), 2);
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0x54, 0x48), 3);
  // Initialising (seen in the car just after waking), no fault flagged
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0x94, 0x44), 0);
  // First frames after waking, and nothing received yet
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0xFC, 0xFF), CmfaEvBattery::FAULT_SEVERITY_UNKNOWN);
  EXPECT_EQ(CmfaEvBattery::decode_fault_severity(0x00, 0x00), CmfaEvBattery::FAULT_SEVERITY_UNKNOWN);
}

TEST_F(CmfaEvBatteryTest, DecodesIsolation) {
  EXPECT_EQ(CmfaEvBattery::decode_isolation_kOhm(0x9C40), 2000);
  EXPECT_EQ(CmfaEvBattery::decode_isolation_kOhm(0x03E8), 50);
  EXPECT_EQ(CmfaEvBattery::decode_isolation_kOhm(0x0000), 0);
  EXPECT_EQ(CmfaEvBattery::decode_isolation_kOhm(0xFFFC), -1);
}

TEST_F(CmfaEvBatteryTest, InfoPageShowsSeverityAndIsolation) {
  EXPECT_TRUE(info_contains("Fault severity: UNKNOWN"));
  EXPECT_TRUE(info_contains("Isolation resistance: UNKNOWN"));

  // Frames from a car (can_log.txt)
  battery->handle_incoming_can_frame(frame(0x127, {0x19, 0x87, 0xE0, 0x54, 0x83, 0x20, 0x02, 0x4A}));
  battery->handle_incoming_can_frame(frame(0x3D7, {0x0A, 0xCD, 0x44, 0x9C, 0x42, 0x66, 0xE9, 0x32}));
  battery->handle_incoming_can_frame(frame(0x431, {0x9C, 0x40}));
  EXPECT_TRUE(info_contains("Fault severity: 0 (0x127 byte 3: 0x54, 0x3D7 byte 2: 0x44)"));
  EXPECT_TRUE(info_contains("Isolation resistance: 2000k&Omega; (0x431: 0x9C40)"));

  // Frames from a pack run by the emulator (can_dump_spring_from_battery_only.txt)
  battery->handle_incoming_can_frame(frame(0x127, {0x00, 0x87, 0xF4, 0x64, 0x6A, 0xD0, 0x02, 0x35}));
  battery->handle_incoming_can_frame(frame(0x3D7, {0x24, 0xB6, 0x44, 0x03, 0xEA, 0x4C, 0xD1, 0x1F}));
  battery->handle_incoming_can_frame(frame(0x431, {0x03, 0xE8}));
  EXPECT_TRUE(info_contains("Fault severity: 2 (0x127 byte 3: 0x64, 0x3D7 byte 2: 0x44)"));
  EXPECT_TRUE(info_contains("Isolation resistance: 50k&Omega; (0x431: 0x03E8)"));
}

TEST_F(CmfaEvBatteryTest, ReadsSafetyModeRootCause) {
  EXPECT_TRUE(info_contains("Safety mode root cause (0x9216): UNKNOWN"));
  run(30000);
  EXPECT_TRUE(info_contains("Safety mode root cause (0x9216): 0x0B"));
}

TEST_F(CmfaEvBatteryTest, InfoPageShowsSoc) {
  EXPECT_TRUE(info_contains("Cell SOC min: UNKNOWN"));
  EXPECT_TRUE(info_contains("Cell SOC max: UNKNOWN"));
  EXPECT_TRUE(info_contains("Cell SOC delta: UNKNOWN"));
  run(30000);
  EXPECT_TRUE(info_contains("SOC Z: 63"));
  EXPECT_TRUE(info_contains("Cell SOC min: 62.83"));
  EXPECT_TRUE(info_contains("Cell SOC max: 67.15"));
  EXPECT_TRUE(info_contains("Cell SOC delta: 4.32"));
}

TEST_F(CmfaEvBatteryTest, ReadDtcQueriesBothControllers) {
  run(500);
  battery->read_DTC();
  run(2000);

  EXPECT_EQ(diag_requests(), (std::vector<Request>{{LBC_REQ, 0x19}, {LBC2_REQ, 0x19}}));

  // LBC2's code is not mixed into the datalayer
  const auto& lbc = datalayer.battery.dtc;
  EXPECT_FALSE(lbc.dtc_read_failed);
  ASSERT_EQ(lbc.dtc_count, 1);
  EXPECT_EQ(lbc.dtc_codes[0], 0x1B0301u);

  const std::string html(battery->get_uds_dtc_html().c_str());
  const size_t lbc2_section = html.find("LBC2 Diagnostic Trouble Codes");
  ASSERT_NE(lbc2_section, std::string::npos);
  EXPECT_LT(html.find("P1B0301"), lbc2_section);
  const size_t lbc2_code = html.find("P1B2600");
  ASSERT_NE(lbc2_code, std::string::npos);
  EXPECT_GT(lbc2_code, lbc2_section);
  // The JSON loader has fixed element IDs, so it may appear only once
  const size_t loader = html.find("id='dtcJsonStatus'");
  ASSERT_NE(loader, std::string::npos);
  EXPECT_EQ(html.find("id='dtcJsonStatus'", loader + 1), std::string::npos);
}

TEST_F(CmfaEvBatteryTest, ClearDtcClearsBothControllersThenReadsBack) {
  run(500);
  battery->reset_DTC();
  run(4000);

  EXPECT_EQ(
      diag_requests(),
      (std::vector<Request>{
          {LBC_REQ, 0x10}, {LBC_REQ, 0x14}, {LBC2_REQ, 0x10}, {LBC2_REQ, 0x14}, {LBC_REQ, 0x19}, {LBC2_REQ, 0x19}}));
}

TEST_F(CmfaEvBatteryTest, SilentLbc2FailsOnlyItsOwnReadAndScanResumes) {
  lbc2_present = false;
  run(500);
  battery->read_DTC();
  run(10000);

  EXPECT_FALSE(datalayer.battery.dtc.dtc_read_failed);
  EXPECT_EQ(datalayer.battery.dtc.dtc_count, 1);
  EXPECT_NE(std::string(battery->get_uds_dtc_html().c_str()).find("Last DTC read failed"), std::string::npos);

  // The PID scan never goes to LBC2, and carries on with the LBC afterwards
  for (const Request& r : requests) {
    EXPECT_FALSE(r.first == LBC2_REQ && r.second == 0x22);
  }
  EXPECT_EQ(requests.back(), (Request{LBC_REQ, 0x22}));
}

TEST_F(CmfaEvBatteryTest, NvrolResetStillRunsOnTheLbc) {
  run(500);
  battery->reset_NVROL();
  run(1000);

  // The routine is refused by the simulated LBC, which ends the sequence
  EXPECT_EQ(diag_requests(), (std::vector<Request>{{LBC_REQ, 0x10}, {LBC_REQ, 0x31}}));
}

TEST_F(CmfaEvBatteryTest, VehicleTimeCountsUpAcrossMillisWrap) {
  start((1ULL << 32) - 150000);  // 2.5 minutes before millis() wraps
  run(300000);

  ASSERT_FALSE(times_sent.empty());
  EXPECT_EQ(times_sent.front(), 0x1BB6FFu);  // Continues from the pack's time
  for (size_t i = 1; i < times_sent.size(); i++) {
    ASSERT_GE(times_sent[i], times_sent[i - 1]);
    ASSERT_LE(times_sent[i], times_sent[i - 1] + 1);
  }
  EXPECT_EQ(times_sent.back(), 0x1BB6FFu + 4);  // Carries into the next byte
}

}  // namespace
