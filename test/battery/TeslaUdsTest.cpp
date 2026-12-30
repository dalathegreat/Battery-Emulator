#include <gtest/gtest.h>
#include <cstring>
#include <vector>

#include "../../Software/src/battery/BATTERIES.h"
#include "../../Software/src/battery/TESLA-BATTERY.h"
#include "../../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/datalayer/datalayer_extended.h"
#include "../../Software/src/devboard/utils/events.h"

#include "Arduino.h"

void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

// Host tests for the UDS side of the Model 3/Y integration: the reset, isolation and part number sequences on 0x602/0x612,
// the balancing status, and the per brick bleed time read. The test plays the BMS: it reads each request the integration
// sends (reassembled from the ISO-TP frames) and answers it.

namespace {

using Bytes = std::vector<uint8_t>;

class TeslaUdsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_type_ = user_selected_battery_type;
    saved_contactor_control_ = contactor_control_enabled;
    user_selected_battery_type = BatteryType::TeslaModel3Y;
    contactor_control_enabled = false;
    datalayer.battery.status = {};
    datalayer_extended.tesla = {};
    reset_all_events();
    now_ = 100000;
    set_millis64(now_);
    clear_transmitted_frames();
    seen_ = 0;
    pack_ = new TeslaBattery();
    pack_->setup();
  }

  void TearDown() override {
    delete pack_;
    user_selected_battery_type = saved_type_;
    contactor_control_enabled = saved_contactor_control_;
  }

  void Pump(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
      now_ += 10;
      set_millis64(now_);
      pack_->transmit_can(now_);
    }
  }

  void Rx(uint32_t id, const Bytes& data) {
    CAN_frame frame = {};
    frame.ID = id;
    frame.DLC = 8;
    memcpy(frame.data.u8, data.data(), data.size());
    pack_->handle_incoming_can_frame(frame);
  }

  // The next 0x602 request frame the driver sent, false when there is none
  bool NextUdsFrame(CAN_frame* out) {
    const std::vector<CAN_frame>& sent = get_transmitted_frames();
    while (seen_ < sent.size()) {
      const CAN_frame& frame = sent[seen_++];
      if (frame.ID == 0x602 && (frame.data.u8[0] & 0xF0) != 0x30) {  // Not the driver's own flow control
        *out = frame;
        return true;
      }
    }
    return false;
  }

  // The most recent frame the driver sent to a given ID (e.g. an HVP/PCS ECUReset), false when there is none
  bool SentFrameTo(uint32_t id, CAN_frame* out) {
    const std::vector<CAN_frame>& sent = get_transmitted_frames();
    for (size_t i = sent.size(); i > 0; i--) {
      if (sent[i - 1].ID == id) {
        *out = sent[i - 1];
        return true;
      }
    }
    return false;
  }

  // The next complete request (service ID first), empty when the driver sends none within a second
  Bytes NextRequest() {
    CAN_frame frame;
    for (int i = 0; i < 100 && !NextUdsFrame(&frame); i++) {
      Pump(10);
      if (i == 99 && !NextUdsFrame(&frame)) {
        return {};
      }
    }
    const uint8_t* d = frame.data.u8;
    if ((d[0] & 0xF0) == 0x00) {
      return Bytes(d + 1, d + 1 + d[0]);
    }
    const size_t length = ((d[0] & 0x0F) << 8) | d[1];
    Bytes request(d + 2, d + 8);
    Rx(0x612, {0x30, 0x00, 0x00});  // Flow control: send the rest
    while (request.size() < length) {
      Pump(10);
      while (request.size() < length && NextUdsFrame(&frame)) {
        request.insert(request.end(), frame.data.u8 + 1, frame.data.u8 + 8);
      }
    }
    request.resize(length);
    return request;
  }

  // Answer as the BMS, with ISO-TP framing
  void Reply(const Bytes& response) {
    if (response.size() <= 7) {
      Bytes frame = {static_cast<uint8_t>(response.size())};
      frame.insert(frame.end(), response.begin(), response.end());
      Rx(0x612, frame);
    } else {
      Bytes frame = {static_cast<uint8_t>(0x10 | (response.size() >> 8)), static_cast<uint8_t>(response.size())};
      frame.insert(frame.end(), response.begin(), response.begin() + 6);
      Rx(0x612, frame);
      Pump(20);  // The driver answers with flow control
      uint8_t sequence = 1;
      for (size_t offset = 6; offset < response.size(); offset += 7) {
        frame = {static_cast<uint8_t>(0x20 | (sequence++ & 0x0F))};
        for (size_t i = offset; i < offset + 7 && i < response.size(); i++) {
          frame.push_back(response[i]);
        }
        Rx(0x612, frame);
      }
    }
    Pump(20);
  }

  // 0x212 BMS_status with the BMS contactor state (1 = open, 4 = closed)
  void ContactorState(uint8_t state) { Rx(0x212, {0x00, state}); }

  // 0x372 mux 3 balancing state, 0x3B2 mux 39 lifetime bleed seconds
  void BalanceState(uint8_t state) { Rx(0x372, {0x03, state}); }
  void BleedTotal(uint32_t seconds) {
    Rx(0x3B2,
       {39, static_cast<uint8_t>(seconds), static_cast<uint8_t>(seconds >> 8), static_cast<uint8_t>(seconds >> 16)});
  }

  // One result page of routine 0x0434: bricks first..last, every brick at `seconds` except `moved` (one more second)
  static Bytes BleedPage(uint16_t first, uint16_t last, uint32_t seconds, uint16_t moved = 0) {
    Bytes page = {0x71,
                  0x03,
                  0x04,
                  0x34,
                  static_cast<uint8_t>(first >> 8),
                  static_cast<uint8_t>(first),
                  static_cast<uint8_t>(last >> 8),
                  static_cast<uint8_t>(last)};
    for (uint16_t brick = first; brick <= last; brick++) {
      const uint32_t value = seconds + (brick == moved ? 1 : 0);
      page.insert(page.end(), {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16),
                               static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)});
    }
    return page;
  }

  // A complete bleed time read of a 96 brick pack, two pages of 48
  void AnswerBleedRead(uint16_t moved) {
    EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
    Reply({0x50, 0x03});
    EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x34}));
    Reply({0x71, 0x01, 0x04, 0x34, 0x00, 96});
    EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 1}));
    Reply(BleedPage(1, 48, 5000, moved));
    EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 49}));
    Reply(BleedPage(49, 96, 5000, moved));
  }

  static uint8_t Count(EVENTS_ENUM_TYPE event) { return get_event_pointer(event)->occurences; }

  TeslaBattery* pack_ = nullptr;
  uint64_t now_ = 0;
  size_t seen_ = 0;
  BatteryType saved_type_ = BatteryType::None;
  bool saved_contactor_control_ = false;
};

TEST_F(TeslaUdsTest, BmsResetIsExtendedSessionThenEcuReset) {
  ContactorState(1);
  pack_->reset_BMS();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x11, 0x01}));
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_SUCCESS), 0);
  Reply({0x51, 0x01});

  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 0);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, BmsResetIsRefusedWithContactorsClosed) {
  ContactorState(4);
  pack_->reset_BMS();
  pack_->update_values();

  EXPECT_TRUE(NextRequest().empty());
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 1);
}

TEST_F(TeslaUdsTest, BmsResetFailsOnNegativeResponse) {
  ContactorState(1);
  pack_->reset_BMS();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x7F, 0x10, 0x22});

  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 1);
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_SUCCESS), 0);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, EcuResetIsNotRepeatedWhenTheResponseIsLost) {
  ContactorState(1);
  pack_->reset_BMS();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x11, 0x01}));
  Pump(5000);

  EXPECT_TRUE(NextRequest().empty());
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 1);
}

TEST_F(TeslaUdsTest, SocResetUnlocksWithTheSeedTheBmsSent) {
  ContactorState(1);
  pack_->reset_SOC();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x27, 0x05}));
  Bytes seed = {0x67, 0x05};
  Bytes key = {0x27, 0x06};
  for (uint8_t i = 0; i < 16; i++) {
    seed.push_back(0xA0 + i);
    key.push_back((0xA0 + i) ^ 0x35);
  }
  Reply(seed);
  EXPECT_EQ(NextRequest(), key);
  Reply({0x67, 0x06});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x07}));
  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_SUCCESS), 0);
  Reply({0x71, 0x01, 0x04, 0x07, 0x01});
  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_SUCCESS), 1);

  // Applied by a default session and an ECU reset
  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x01}));
  Reply({0x50, 0x01});
  EXPECT_EQ(NextRequest(), Bytes({0x11, 0x01}));
  Reply({0x51, 0x01});
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_FAIL), 0);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, SocResetReportsWhenTheResetThatAppliesItCannotBeSent) {
  ContactorState(1);
  pack_->reset_SOC();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x27, 0x05}));
  Reply(Bytes(18, 0x67));
  EXPECT_EQ(NextRequest().size(), 18u);
  Reply({0x67, 0x06});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x07}));
  Rx(0x602, {0x02, 0x3E, 0x00});  // An external diagnostic tool appears: new requests are held back
  Reply({0x71, 0x01, 0x04, 0x07, 0x01});

  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 1);
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_SUCCESS), 0);
}

TEST_F(TeslaUdsTest, SocResetFailsWhenTheRoutineReportsFailure) {
  ContactorState(1);
  pack_->reset_SOC();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x27, 0x05}));
  Reply(Bytes(18, 0x67));
  EXPECT_EQ(NextRequest().size(), 18u);
  Reply({0x67, 0x06});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x07}));
  Reply({0x71, 0x01, 0x04, 0x07, 0x00});

  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_FAIL), 1);
  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_SUCCESS), 0);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, SocResetFailsOnAShortSeed) {
  ContactorState(1);
  pack_->reset_SOC();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x27, 0x05}));
  Reply({0x67, 0x05, 0x01, 0x02});

  EXPECT_EQ(Count(EVENT_BATTERY_SOC_RESET_FAIL), 1);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, IsolationClearIsLevel19ThenResetCountersAndClearInternalAlert) {
  pack_->clear_isolation();
  pack_->update_values();
  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_REQ), 1);

  EXPECT_EQ(NextRequest(), Bytes({0x27, 0x13}));  // SecurityAccess level 19 requestSeed
  Bytes seed = {0x67, 0x13};
  Bytes key = {0x27, 0x14};  // sendKey level 19
  for (uint8_t i = 0; i < 16; i++) {
    seed.push_back(i);
    key.push_back(i ^ 0x35);
  }
  Reply(seed);
  EXPECT_EQ(NextRequest(), key);
  Reply({0x67, 0x14});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x36}));  // RESET_ISOLATION_COUNTERS
  Reply({0x71, 0x01, 0x04, 0x36});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x44}));  // CLEAR_INTERNAL_ISOLATION_ALERT
  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_SUCCESS), 0);
  Reply({0x71, 0x01, 0x04, 0x44});

  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_FAIL), 0);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, IsolationClearFailsWhenTheBmsRejectsTheUnlock) {
  pack_->clear_isolation();
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x27, 0x13}));
  Reply({0x7F, 0x27, 0x35});  // invalidKey - exactly what later firmware returns for the fixed key

  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_FAIL), 1);
  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_SUCCESS), 0);
  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, HvpResetSendsEcuResetToTheHvpWhenContactorsAreOpen) {
  ContactorState(1);
  pack_->reset_HVP();
  pack_->update_values();
  Pump(50);

  CAN_frame frame;
  ASSERT_TRUE(SentFrameTo(0x610, &frame));  // HVP request address
  EXPECT_EQ(frame.data.u8[0], 0x02);
  EXPECT_EQ(frame.data.u8[1], 0x11);  // ECUReset
  EXPECT_EQ(frame.data.u8[2], 0x81);  // hardReset, positive response suppressed
  EXPECT_EQ(Count(EVENT_HVP_RESET_REQ_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_HVP_RESET_REQ_FAIL), 0);
}

TEST_F(TeslaUdsTest, PcsResetSendsEcuResetToThePcsWhenContactorsAreOpen) {
  ContactorState(1);
  pack_->reset_PCS();
  pack_->update_values();
  Pump(50);

  CAN_frame frame;
  ASSERT_TRUE(SentFrameTo(0x628, &frame));  // PCS request address
  EXPECT_EQ(frame.data.u8[1], 0x11);
  EXPECT_EQ(frame.data.u8[2], 0x81);
  EXPECT_EQ(Count(EVENT_PCS_RESET_REQ_SUCCESS), 1);
}

TEST_F(TeslaUdsTest, HvpAndPcsResetRequestedTogetherAreBothSent) {
  ContactorState(1);
  pack_->reset_HVP();
  pack_->reset_PCS();
  pack_->update_values();
  Pump(50);

  CAN_frame frame;
  EXPECT_TRUE(SentFrameTo(0x610, &frame));
  EXPECT_TRUE(SentFrameTo(0x628, &frame));
  EXPECT_EQ(Count(EVENT_HVP_RESET_REQ_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_PCS_RESET_REQ_SUCCESS), 1);
}

TEST_F(TeslaUdsTest, ResetEventsNameThePackThatRaisedThem) {
  pack_->battery_index = 2;
  ContactorState(4);
  pack_->reset_HVP();
  pack_->reset_PCS();
  pack_->clear_isolation();
  pack_->update_values();

  EXPECT_EQ(Count(EVENT_HVP_RESET_REQ_FAIL_BAT2), 1);
  EXPECT_EQ(Count(EVENT_PCS_RESET_REQ_FAIL_BAT2), 1);
  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_REQ_BAT2), 1);
  EXPECT_EQ(Count(EVENT_HVP_RESET_REQ_FAIL), 0);
  EXPECT_EQ(Count(EVENT_PCS_RESET_REQ_FAIL), 0);
  EXPECT_EQ(Count(EVENT_ISOLATION_CLEAR_REQ), 0);
}

TEST_F(TeslaUdsTest, HvpAndPcsResetAreRefusedWithContactorsClosed) {
  ContactorState(4);  // closed
  pack_->reset_HVP();
  pack_->reset_PCS();
  pack_->update_values();
  Pump(50);

  CAN_frame frame;
  EXPECT_FALSE(SentFrameTo(0x610, &frame));
  EXPECT_FALSE(SentFrameTo(0x628, &frame));
  EXPECT_EQ(Count(EVENT_HVP_RESET_REQ_FAIL), 1);
  EXPECT_EQ(Count(EVENT_PCS_RESET_REQ_FAIL), 1);
}

TEST_F(TeslaUdsTest, PartNumberIsReadOnceTheSerialNumberIsKnown) {
  Rx(0x72A, {0x00, 'T', 'G', '3', '2', '1', '2', '0'});
  Rx(0x72A, {0x01, '2', '0', '0', '3', 'A', 'H', 'X'});
  pack_->update_values();

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x22, 0xF0, 0x14}));
  Reply({0x62, 0xF0, 0x14, '1', '1', '0', '4', '4', '2', '3', '-', '0', '0', '-', 'M'});
  pack_->update_values();

  EXPECT_EQ(0, memcmp(datalayer_extended.tesla.battery_partNumber, "1104423-00-M", 12));
  EXPECT_TRUE(NextRequest().empty());  // Not asked for again
}

TEST_F(TeslaUdsTest, AResetRequestedWhileAnotherSequenceWaitsRunsAfterIt) {
  ContactorState(1);
  Rx(0x72A, {0x00, 'T', 'G', '3', '2', '1', '2', '0'});
  Rx(0x72A, {0x01, '2', '0', '0', '3', 'A', 'H', 'X'});
  pack_->update_values();  // Queues the part number read
  pack_->reset_BMS();
  pack_->update_values();
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 0);

  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x22, 0xF0, 0x14}));
  Reply({0x62, 0xF0, 0x14, '1', '1', '0', '4', '4', '2', '3', '-', '0', '0', '-', 'M'});

  pack_->update_values();
  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x11, 0x01}));
  Reply({0x51, 0x01});
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_SUCCESS), 1);
  EXPECT_EQ(Count(EVENT_BMS_RESET_REQ_FAIL), 0);
}

TEST_F(TeslaUdsTest, BalancingFollowsTheStatePage) {
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_UNKNOWN);

  BalanceState(0);
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);
  EXPECT_EQ(Count(EVENT_BALANCING_END), 0);

  BalanceState(1);
  pack_->update_values();
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_ACTIVE);
  EXPECT_EQ(Count(EVENT_BALANCING_START), 1);

  BalanceState(12);  // Voltage sense harness test
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);
  EXPECT_EQ(Count(EVENT_BALANCING_END), 1);

  BalanceState(5);  // Not a state this driver knows
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_UNKNOWN);
}

TEST_F(TeslaUdsTest, WithoutTheStatePageTheLifetimeCounterDecides) {
  BleedTotal(73112);
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);

  BleedTotal(73142);  // 30 s later, 30 s more
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_ACTIVE);
  EXPECT_EQ(datalayer_extended.tesla.BMS_cumulativeBleedTime_s, 73142u);

  BleedTotal(73142);
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);

  BleedTotal(99999);  // Not a step a 30 s counter can make
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);
  BleedTotal(99000);  // Backwards
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);
}

TEST_F(TeslaUdsTest, TheStatePageWinsOverTheCounter) {
  BalanceState(0);
  BleedTotal(100);
  BleedTotal(130);
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.balancing_status, BALANCING_STATUS_READY);
}

TEST_F(TeslaUdsTest, BalanceTimeThisCycleIsHalfSeconds) {
  Rx(0x3B2, {35, 0x00, 0x00, 0xD5, 0x02});  // 725 half seconds
  EXPECT_EQ(datalayer_extended.tesla.BMS_balanceTimeThisCycle_s, 362);
  EXPECT_TRUE(datalayer_extended.tesla.BMS_balanceTimeThisCycle_seen);
}

TEST_F(TeslaUdsTest, BricksWhoseBleedTimeMovedAreMarkedWhileBalancing) {
  BalanceState(1);
  pack_->update_values();
  AnswerBleedRead(0);  // First read is the baseline
  EXPECT_FALSE(datalayer_extended.tesla.brick_bleed_valid);

  Pump(30000);
  pack_->update_values();
  AnswerBleedRead(60);
  EXPECT_TRUE(datalayer_extended.tesla.brick_bleed_valid);
  EXPECT_EQ(datalayer_extended.tesla.brick_bleed_active, 1);
  EXPECT_EQ(datalayer_extended.tesla.brick_bleed_count, 96);
  EXPECT_TRUE(datalayer.battery.status.cell_balancing_status.get(59));
  EXPECT_FALSE(datalayer.battery.status.cell_balancing_status.get(58));

  pack_->update_values();
  EXPECT_TRUE(NextRequest().empty());  // Not before the next 30 s

  BalanceState(0);
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.brick_bleed_valid);
  EXPECT_FALSE(datalayer.battery.status.cell_balancing_status.get(59));
  EXPECT_EQ(datalayer_extended.tesla.brick_bleed_active, 0);
}

TEST_F(TeslaUdsTest, MalformedBleedPagesEndTheRead) {
  BalanceState(1);
  pack_->update_values();
  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x34}));
  Reply({0x71, 0x01, 0x04, 0x34, 0x00, 96});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 1}));
  Reply(BleedPage(0, 47, 5000));  // Bricks count from 1

  EXPECT_TRUE(NextRequest().empty());
  EXPECT_FALSE(datalayer_extended.tesla.brick_bleed_valid);
}

TEST_F(TeslaUdsTest, ABleedPageThatIsNotTheOneAskedForEndsTheRead) {
  BalanceState(1);
  pack_->update_values();
  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x34}));
  Reply({0x71, 0x01, 0x04, 0x34, 0x00, 96});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 1}));
  Reply(BleedPage(1, 48, 5000));
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 49}));
  Reply(BleedPage(1, 48, 5000));  // The first page again: asking on would never end

  EXPECT_TRUE(NextRequest().empty());
  EXPECT_FALSE(datalayer_extended.tesla.brick_bleed_valid);
}

TEST_F(TeslaUdsTest, ABrickCountPastThePackEndsTheRead) {
  BalanceState(1);
  pack_->update_values();
  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x34}));
  Reply({0x71, 0x01, 0x04, 0x34, 0x01, 0x00});  // 256 bricks

  EXPECT_TRUE(NextRequest().empty());
}

TEST_F(TeslaUdsTest, AShortBleedPageIsContinuedFromWhereItStopped) {
  BalanceState(1);
  pack_->update_values();
  EXPECT_EQ(NextRequest(), Bytes({0x10, 0x03}));
  Reply({0x50, 0x03});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x01, 0x04, 0x34}));
  Reply({0x71, 0x01, 0x04, 0x34, 0x00, 96});
  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 1}));
  Bytes page = BleedPage(1, 48, 5000);
  page.resize(8 + 10 * 4);  // Claims 48 bricks, holds 10
  Reply(page);

  EXPECT_EQ(NextRequest(), Bytes({0x31, 0x03, 0x04, 0x34, 0x00, 11}));
}

}  // namespace
