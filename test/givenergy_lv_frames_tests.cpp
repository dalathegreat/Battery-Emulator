#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "../Software/src/inverter/GIVENERGY-LV-FRAMES.h"

// Wire tests for the GivEnergy LV battery protocol. Every captured frame here
// comes from a G3 (D0.316-A0.316) talking to a GivEnergy 8.2 kWh battery on
// BMS firmware 3020, 2026-09-27. The battery's serial is replaced with
// EM2026G001 and the CRC recomputed.

namespace {

std::vector<uint8_t> with_crc(std::vector<uint8_t> frame) {
  const uint16_t crc = givenergy_lv::crc16(frame.data(), frame.size());
  frame.push_back(crc & 0xFF);
  frame.push_back(crc >> 8);
  return frame;
}

// The inverter's HR0..HR27 poll to device 1, sent every ~245 ms.
const std::vector<uint8_t> kHrPoll = {0x01, 0x03, 0x00, 0x00, 0x00, 0x1C, 0x44, 0x03};

// The values behind the captured replies below, in wire units.
givenergy_lv::Snapshot captured_snapshot() {
  givenergy_lv::Snapshot s{};
  std::strcpy(s.serial, "EM2026G001");
  s.firmware = 3020;
  s.capacity_Ah = 160;
  s.clock_hash = 0x3448A151;
  s.status = 0x00CF;
  s.alarms = 0;
  s.soc_pct = 100;
  s.voltage_cV = 5617;
  s.current_cA = -11;
  s.temperature_C = 26;
  s.limit_cA = 9000;
  s.charge_limit_cA = 320;  // the BMS cut charging to 3.20 A at the top of charge
  s.discharge_limit_cA = 8000;
  const int16_t sensors[5] = {260, 253, 253, 260, 259};
  std::memcpy(s.sensor_temps_dC, sensors, sizeof(sensors));
  s.cell_count = 16;
  s.cycles = 740;
  s.pack_voltage_mV = 56224;
  s.cell_sum_mV = 56155;
  s.current_mA = -105;
  s.full_capacity_cAh = 14766;
  s.design_capacity_cAh = 16000;
  s.remaining_cAh = 14256;
  s.block2_soc_pct = 97;
  s.block2_word28 = 0x0610;
  s.block2_word32 = 0;
  const uint16_t cells[16] = {3517, 3520, 3509, 3472, 3506, 3507, 3511, 3519,
                              3512, 3514, 3511, 3514, 3515, 3504, 3509, 3515};
  std::memcpy(s.cells_mV, cells, sizeof(cells));
  s.temp_max_dC = 260;
  s.temp_min_dC = 253;
  s.cell_max_mV = 3520;
  s.cell_min_mV = 3472;
  return s;
}

std::vector<uint8_t> reply_to(const std::vector<uint8_t>& request, const givenergy_lv::Snapshot& s) {
  uint8_t out[givenergy_lv::MAX_REPLY_LEN];
  const size_t len = givenergy_lv::build_reply(request.data(), s, out);
  return std::vector<uint8_t>(out, out + len);
}

// Captured reply to kHrPoll.
const std::vector<uint8_t> kCapturedHr = {
    0x01, 0x03, 0x38, 0x00, 0x65, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x45, 0x4D, 0x32,
    0x30, 0x32, 0x36, 0x47, 0x30, 0x30, 0x31, 0xFF, 0xFF, 0x00, 0xA0, 0x00, 0x30, 0x0B, 0xCC, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0xA1, 0x51, 0x34, 0x48, 0x00, 0xCF, 0x00, 0x00, 0x00, 0x64, 0x15,
    0xF1, 0xFF, 0xF5, 0x00, 0x1A, 0x23, 0x28, 0x01, 0x40, 0x1F, 0x40, 0x9F, 0xE9,
};

const std::vector<uint8_t> kBlock1Poll = {0x01, 0x04, 0x00, 0x00, 0x00, 0x15, 0x31, 0xC5};
const std::vector<uint8_t> kBlock2Poll = {0x01, 0x04, 0x00, 0x15, 0x00, 0x13, 0xA0, 0x03};
const std::vector<uint8_t> kBlock3Poll = {0x01, 0x04, 0x00, 0x28, 0x00, 0x14, 0x70, 0x0D};

const std::vector<uint8_t> kCapturedBlock1 = {
    0x01, 0x04, 0x00, 0x00, 0x45, 0x4D, 0x32, 0x30, 0x32, 0x36, 0x47, 0x30, 0x30, 0x31, 0x20, 0x20,
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x01, 0x04, 0x00, 0xFD, 0x00, 0xFD,
    0x01, 0x04, 0x01, 0x03, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x26, 0x18,
};
const std::vector<uint8_t> kCapturedBlock2 = {
    0x01, 0x04, 0x00, 0x15, 0x10, 0x02, 0xE4, 0x00, 0x00, 0xDB, 0xA0, 0xDB, 0x5B, 0xFF, 0xFF,
    0xFF, 0x97, 0x00, 0x00, 0x39, 0xAE, 0x00, 0x00, 0x3E, 0x80, 0x00, 0x00, 0x37, 0xB0, 0x61,
    0x00, 0x00, 0x06, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0B, 0xCC, 0x00, 0xE2, 0x10,
};
const std::vector<uint8_t> kCapturedBlock3 = {
    0x01, 0x04, 0x00, 0x28, 0x0D, 0xBD, 0x0D, 0xC0, 0x0D, 0xB5, 0x0D, 0x90, 0x0D, 0xB2, 0x0D, 0xB3,
    0x0D, 0xB7, 0x0D, 0xBF, 0x0D, 0xB8, 0x0D, 0xBA, 0x0D, 0xB7, 0x0D, 0xBA, 0x0D, 0xBB, 0x0D, 0xB0,
    0x0D, 0xB5, 0x0D, 0xBB, 0x01, 0x04, 0x00, 0xFD, 0x0D, 0xC0, 0x0D, 0x90, 0xB0, 0x25,
};

// What the battery sends for the empty slots 2 to 5 (unchanged: no serial in them).
const std::vector<uint8_t> kCapturedEmptyBlock1Device2 = {
    0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF5, 0x56, 0xF5, 0x56, 0xF5, 0x56,
    0xF5, 0x56, 0xF5, 0x56, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA9, 0xBB,
};
const std::vector<uint8_t> kCapturedEmptyBlock2Device3 = {
    0x03, 0x04, 0x00, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x2C,
};
const std::vector<uint8_t> kCapturedEmptyBlock3Device4 = {
    0x04, 0x04, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xF5, 0x56, 0xF5, 0x56, 0x00, 0x00, 0x00, 0x00, 0x5C, 0x2E,
};

}  // namespace

TEST(GivEnergyLvFrames, RecognisesCapturedRequests) {
  EXPECT_TRUE(givenergy_lv::is_request(kHrPoll.data()));
  const uint8_t block2_device5[] = {0x05, 0x04, 0x00, 0x15, 0x00, 0x13, 0xA1, 0x87};
  EXPECT_TRUE(givenergy_lv::is_request(block2_device5));
}

TEST(GivEnergyLvFrames, RejectsBadCrcAndOtherFunctions) {
  std::vector<uint8_t> corrupted = kHrPoll;
  corrupted[5] = 0x1D;
  EXPECT_FALSE(givenergy_lv::is_request(corrupted.data()));
  // FC16 with a valid CRC: the battery never answers it.
  EXPECT_FALSE(givenergy_lv::is_request(with_crc({0x01, 0x10, 0x00, 0x00, 0x00, 0x01}).data()));
}

TEST(GivEnergyLvFrames, FullHoldingPollMatchesCapture) {
  EXPECT_EQ(reply_to(kHrPoll, captured_snapshot()), kCapturedHr);
}

TEST(GivEnergyLvFrames, ShortPollReturnsHr17ToHr25) {
  // The ARM switches to this poll when HR109 is not 1.
  std::vector<uint8_t> expected = {0x01, 0x03, 18};
  expected.insert(expected.end(), kCapturedHr.begin() + 3 + 34, kCapturedHr.begin() + 3 + 52);
  EXPECT_EQ(reply_to(with_crc({0x01, 0x03, 0x00, 0x11, 0x00, 0x09}), captured_snapshot()), with_crc(expected));
}

TEST(GivEnergyLvFrames, PollPastHr27IsRejected) {
  EXPECT_EQ(reply_to(with_crc({0x01, 0x03, 0x00, 0x10, 0x00, 0x0D}), captured_snapshot()),
            with_crc({0x01, 0x83, 0x02}));
}

TEST(GivEnergyLvFrames, HoldingPollToAnEmptySlotGetsNoReply) {
  EXPECT_TRUE(reply_to(with_crc({0x02, 0x03, 0x00, 0x00, 0x00, 0x1C}), captured_snapshot()).empty());
}

TEST(GivEnergyLvFrames, PackBlocksMatchCapture) {
  const givenergy_lv::Snapshot s = captured_snapshot();
  EXPECT_EQ(reply_to(kBlock1Poll, s), kCapturedBlock1);
  EXPECT_EQ(reply_to(kBlock2Poll, s), kCapturedBlock2);
  EXPECT_EQ(reply_to(kBlock3Poll, s), kCapturedBlock3);
}

TEST(GivEnergyLvFrames, EmptySlotsMatchCapture) {
  const givenergy_lv::Snapshot s = captured_snapshot();
  EXPECT_EQ(reply_to({0x02, 0x04, 0x00, 0x00, 0x00, 0x15, 0x31, 0xF6}, s), kCapturedEmptyBlock1Device2);
  EXPECT_EQ(reply_to({0x03, 0x04, 0x00, 0x15, 0x00, 0x13, 0xA1, 0xE1}, s), kCapturedEmptyBlock2Device3);
  EXPECT_EQ(reply_to({0x04, 0x04, 0x00, 0x28, 0x00, 0x14, 0x70, 0x58}, s), kCapturedEmptyBlock3Device4);
}

TEST(GivEnergyLvFrames, UnknownInputRangeIsRejected) {
  EXPECT_EQ(reply_to(with_crc({0x01, 0x04, 0x00, 0x10, 0x00, 0x04}), captured_snapshot()),
            with_crc({0x01, 0x84, 0x02}));
}

TEST(GivEnergyLvFrames, NegativeTemperaturesAreTwosComplement) {
  givenergy_lv::Snapshot s = captured_snapshot();
  s.sensor_temps_dC[0] = -52;  // -5.2 °C in a winter garage
  s.temp_min_dC = -52;
  const std::vector<uint8_t> block1 = reply_to(kBlock1Poll, s);
  EXPECT_EQ(block1[4 + 22], 0xFF);
  EXPECT_EQ(block1[4 + 23], 0xCC);
  const std::vector<uint8_t> block3 = reply_to(kBlock3Poll, s);
  EXPECT_EQ(block3[4 + 34], 0xFF);
  EXPECT_EQ(block3[4 + 35], 0xCC);
}

TEST(GivEnergyLvFrames, WritesGetTheBatterysFiveByteReply) {
  // A GivEnergy BMS on firmware 3020 or 3022 doesn't echo a write: it sends its own address, 6, a
  // status byte that is always 0 and the CRC, low byte first, whatever the register or value.
  // The pack answers writes addressed to the other slots too, with its own address.
  const std::vector<uint8_t> expected = {0x01, 0x06, 0x00, 0x23, 0xA0};
  EXPECT_EQ(reply_to(with_crc({0x01, 0x06, 0x00, 0x02, 0x00, 0x01}), captured_snapshot()), expected);
  EXPECT_EQ(reply_to(with_crc({0x01, 0x06, 0x00, 0x04, 0x00, 0x01}), captured_snapshot()), expected);
  EXPECT_EQ(reply_to(with_crc({0x01, 0x06, 0x00, 0x63, 0x12, 0x34}), captured_snapshot()), expected);
  EXPECT_EQ(reply_to(with_crc({0x03, 0x06, 0x00, 0x01, 0x00, 0x01}), captured_snapshot()), expected);
}

TEST(GivEnergyLvFrames, DevicesOutsideOneToFiveGetNoReply) {
  EXPECT_TRUE(reply_to(with_crc({0x00, 0x04, 0x00, 0x00, 0x00, 0x15}), captured_snapshot()).empty());
  EXPECT_TRUE(reply_to(with_crc({0x06, 0x04, 0x00, 0x00, 0x00, 0x15}), captured_snapshot()).empty());
  EXPECT_TRUE(reply_to(with_crc({0x06, 0x06, 0x00, 0x02, 0x00, 0x01}), captured_snapshot()).empty());
}

TEST(GivEnergyLvFrames, Block2CapacityIsSentAsA32BitValue) {
  // The inverter firmware reads block 2 bytes 13-16 as a u32 BE, 0.01 Ah: 125000 would saturate a
  // 16-bit field.
  givenergy_lv::Snapshot s = captured_snapshot();
  s.full_capacity_cAh = 125000;  // 0x0001E848
  const std::vector<uint8_t> block2 = reply_to(kBlock2Poll, s);
  EXPECT_EQ(block2[4 + 13], 0x00);
  EXPECT_EQ(block2[4 + 14], 0x01);
  EXPECT_EQ(block2[4 + 15], 0xE8);
  EXPECT_EQ(block2[4 + 16], 0x48);
}

TEST(GivEnergyLvFrames, ASerialSettingMustBeTenLettersOrDigits) {
  EXPECT_TRUE(givenergy_lv::valid_serial("EM2026G001"));
  EXPECT_TRUE(givenergy_lv::valid_serial("DX2319G000"));  // a real battery's
  EXPECT_TRUE(givenergy_lv::valid_serial("dx2319g000"));
  EXPECT_FALSE(givenergy_lv::valid_serial(""));
  EXPECT_FALSE(givenergy_lv::valid_serial("DX2319G00"));    // would be padded with a space
  EXPECT_FALSE(givenergy_lv::valid_serial("DX2319G0001"));  // would be cut
  EXPECT_FALSE(givenergy_lv::valid_serial("DX2319 000"));
  EXPECT_FALSE(givenergy_lv::valid_serial("DX2319/000"));
  EXPECT_FALSE(givenergy_lv::valid_serial("DX2319\303\25100"));  // 10 bytes, with an e-acute in UTF-8
}
