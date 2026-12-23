#include <cassert>
#include <iostream>
#include "../include/protocol.h"
#include "../include/receiver.h"
#include "../include/transmitter.h"

// 輔助函式：建立已簽章的有效測試封包
RemotePacket createValidPacket(uint32_t systemId, uint16_t seq, uint8_t type, uint8_t state, uint16_t buttons) {
    RemotePacket pkt{};
    pkt.sync1 = PROTOCOL_SYNC_BYTE1;
    pkt.sync2 = PROTOCOL_SYNC_BYTE2;
    pkt.systemId = systemId;
    pkt.seqNumber = seq;
    pkt.packetType = type;
    pkt.systemState = state;
    pkt.buttonState = buttons;
    pkt.batteryPercent = 95;
    pkt.checksum = calculateCRC16((const uint8_t*)&pkt, sizeof(RemotePacket) - sizeof(uint16_t));
    return pkt;
}

// 發射端 + 接收機聯合測試台：每 1ms 執行一次韌體主迴圈
struct Bench {
    TransmitterEngine tx{20, 100, 40};
    ReceiverEngine rx{0x53595331, 500};
    uint32_t now = 0;
    uint16_t seq = 0;
    uint16_t keys = 0;
    bool estopOpen = false;
    bool linkUp = true;
    int estopPackets = 0;
    bool moved = false; // 期間內是否曾輸出動作繼電器

    void run(uint32_t ms) {
        moved = false;
        for (uint32_t end = now + ms; now < end; now++) {
            tx.update(keys, estopOpen, now);
            if (tx.isTxDue(now)) {
                RemotePacket p = createValidPacket(0x53595331, ++seq, tx.getPacketType(), tx.getState(), tx.getTxMask());
                if (p.packetType == PKT_ESTOP) estopPackets++;
                if (linkUp) rx.processPacket(p, now);
                tx.onTransmitted(now);
            }
            rx.tick(now);
            if (rx.getRelays() & 0x003F) moved = true;
        }
    }
    void start() { keys = 0; run(200); keys = BTN_MASK_START; run(60); keys = 0; run(150); }
};

void testTransmitter() {
    std::cout << "\n[TEST] Running Transmitter Safety Engine Tests...\n";

    std::cout << "  - Checking START engages, even a short 30ms tap... ";
    {
        Bench b; b.run(200);
        b.keys = BTN_MASK_START; b.run(30); b.keys = 0; b.run(200);
        assert(b.rx.isMainEngaged() && b.tx.getState() == STATE_ARMED);
        b.keys = BTN_MASK_UP; b.run(60);
        assert(b.rx.getRelays() & RELAY_UP);
        b.keys = 0; b.run(2); // 放開後立即停止，不等心跳週期
        assert(!(b.rx.getRelays() & RELAY_UP));
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking open E-STOP loop (broken wire) at boot blocks START... ";
    {
        Bench b; b.estopOpen = true; b.start();
        assert(b.tx.getState() == STATE_ESTOP && !b.rx.isMainEngaged());
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking 1ms E-STOP pulse at every phase trips the receiver... ";
    for (uint32_t phase = 0; phase < 120; phase++) {
        Bench b; b.start();
        b.keys = BTN_MASK_UP; b.run(60 + phase);
        assert(b.rx.getRelays() & RELAY_UP);
        b.estopOpen = true; b.run(1); b.estopOpen = false; b.run(1);
        assert(b.rx.getState() == RX_STATE_ESTOP && b.rx.getRelays() == RELAY_NONE);
        b.run(500); // UP 仍按住：不得恢復
        assert(!b.moved && b.estopPackets >= 3 && b.tx.getState() == STATE_STANDBY);
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking START held through E-STOP release does not re-arm... ";
    {
        Bench b; b.start();
        b.estopOpen = true; b.run(50); b.keys = BTN_MASK_START; b.run(50); b.estopOpen = false; b.run(500);
        assert(b.tx.getState() == STATE_STANDBY && !b.rx.isMainEngaged());
        b.start();
        assert(b.rx.isMainEngaged());
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking START is refused while a motion key is held... ";
    {
        Bench b; b.run(200);
        b.keys = BTN_MASK_EAST; b.run(50); b.keys |= BTN_MASK_START; b.run(300);
        assert(b.tx.isStartBlocked() && b.tx.getState() == STATE_STANDBY && !b.rx.isMainEngaged());
        b.keys = BTN_MASK_START; b.run(300); // 只放開方向鍵仍不啟動，須重按 START
        assert(!b.rx.isMainEngaged());
        b.start();
        assert(b.rx.isMainEngaged());
        // 斷訊跳脫後亦同
        b.keys = BTN_MASK_EAST; b.linkUp = false; b.run(700); b.linkUp = true;
        assert(b.rx.getState() == RX_STATE_LOST_LINK);
        b.keys |= BTN_MASK_START; b.run(300);
        assert(!b.moved && !b.rx.isMainEngaged());
        b.start();
        assert(b.rx.isMainEngaged());
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking 20ms debounce rejects contact bounce... ";
    {
        Bench b; b.start();
        for (int i = 0; i < 20; i++) {
            b.keys = BTN_MASK_UP; b.run(10); assert(!b.moved);
            b.keys = 0; b.run(2); assert(!b.moved);
        }
        b.keys = BTN_MASK_UP; b.run(30);
        assert(b.moved);
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking keys held at boot are ignored... ";
    {
        Bench b; b.keys = BTN_MASK_START; b.run(500);
        assert(b.tx.getState() == STATE_STANDBY && !b.rx.isMainEngaged());
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking interlock end to end... ";
    {
        Bench b; b.start();
        b.keys = BTN_MASK_UP | BTN_MASK_DOWN; b.run(100);
        assert(b.tx.getState() == STATE_ERROR && !b.moved && b.rx.isMainEngaged());
    }
    std::cout << "PASSED\n";

    std::cout << "  - Checking receiver refuses START carrying motion... ";
    {
        ReceiverEngine rx(0x53595331, 500);
        rx.processPacket(createValidPacket(0x53595331, 1, PKT_COMMAND, STATE_OPERATING, BTN_MASK_START | BTN_MASK_UP), 10);
        assert(!rx.isMainEngaged());
        rx.processPacket(createValidPacket(0x53595331, 2, PKT_ESTOP, STATE_ESTOP, BTN_MASK_ESTOP), 20);
        rx.processPacket(createValidPacket(0x53595331, 3, PKT_COMMAND, STATE_OPERATING, BTN_MASK_START | BTN_MASK_UP), 30);
        assert(rx.getState() == RX_STATE_ESTOP);
    }
    std::cout << "PASSED\n";
}

int main() {
    std::cout << "[TEST] Running Protocol & Safety Unit Tests...\n";

    // 1. 測試封包結構緊密對齊
    std::cout << "  - Checking RemotePacket size & packing... ";
    assert(sizeof(RemotePacket) == 15);
    std::cout << "PASSED (15 Bytes packed)\n";

    // 2. 測試 CRC16 校驗碼計算
    std::cout << "  - Checking CRC16 calculation... ";
    RemotePacket pkt = createValidPacket(0x53595331, 1, PKT_COMMAND, STATE_OPERATING, BTN_MASK_UP);
    uint16_t crc1 = pkt.checksum;
    assert(crc1 != 0);

    // 修改任意一個位元，CRC 必須改變
    pkt.seqNumber = 2;
    uint16_t crc2 = calculateCRC16((const uint8_t*)&pkt, sizeof(RemotePacket) - sizeof(uint16_t));
    assert(crc1 != crc2);
    std::cout << "PASSED\n";

    // 3. 測試發射端對向互鎖 (Interlock)
    std::cout << "  - Checking Safety Interlock (UP + DOWN collision)... ";
    bool err = false;
    uint16_t safe = applyInterlock(BTN_MASK_UP | BTN_MASK_DOWN, err);
    assert(err == true);
    assert((safe & BTN_MASK_UP) == 0);
    assert((safe & BTN_MASK_DOWN) == 0);
    std::cout << "PASSED\n";

    std::cout << "  - Checking Single Direction (EAST only)... ";
    err = false;
    safe = applyInterlock(BTN_MASK_EAST, err);
    assert(err == false);
    assert(safe == BTN_MASK_EAST);
    std::cout << "PASSED\n";

    // 4. 測試天車接收主機引擎 (ReceiverEngine)
    std::cout << "\n[TEST] Running Crane Receiver Safety Engine Tests...\n";
    ReceiverEngine rx(0x53595331, 500); // 500ms Watchdog

    // 初始狀態確認
    assert(rx.getState() == RX_STATE_DISENGAGED);
    assert(rx.getRelays() == RELAY_NONE);

    // 4.1 拒絕系統識別碼不符的封包
    std::cout << "  - Checking System ID mismatch rejection... ";
    RemotePacket alienPkt = createValidPacket(0xDEADBEEF, 1, PKT_HEARTBEAT, STATE_STANDBY, BTN_MASK_NONE);
    assert(rx.processPacket(alienPkt, 100) == false);
    assert(rx.getPacketsReceived() == 0);
    std::cout << "PASSED\n";

    // 4.2 拒絕 CRC 損壞的封包
    std::cout << "  - Checking CRC error detection... ";
    RemotePacket corruptPkt = createValidPacket(0x53595331, 1, PKT_HEARTBEAT, STATE_STANDBY, BTN_MASK_NONE);
    corruptPkt.checksum ^= 0x1234;
    assert(rx.processPacket(corruptPkt, 110) == false);
    assert(rx.getCrcErrors() == 1);
    std::cout << "PASSED\n";

    // 4.3 正常啟動流程 (按下 START 按鈕)
    std::cout << "  - Checking Start Sequence & Main Contactor engagement... ";
    RemotePacket startPkt = createValidPacket(0x53595331, 2, PKT_COMMAND, STATE_ARMED, BTN_MASK_START);
    assert(rx.processPacket(startPkt, 200) == true);
    assert(rx.getState() == RX_STATE_ENGAGED);
    assert(rx.isMainEngaged() == true);
    assert((rx.getRelays() & RELAY_MAIN) != 0);
    std::cout << "PASSED\n";

    // 4.4 動作控制與接收端二次對向互鎖防呆
    std::cout << "  - Checking Motion Control & Secondary Interlock... ";
    RemotePacket upPkt = createValidPacket(0x53595331, 3, PKT_COMMAND, STATE_OPERATING, BTN_MASK_UP);
    rx.processPacket(upPkt, 250);
    assert((rx.getRelays() & RELAY_UP) != 0);
    assert((rx.getRelays() & RELAY_DOWN) == 0);

    // 若封包同時帶有 UP + DOWN (模擬惡意或故障封包)，接收端必須全數抑制
    RemotePacket conflictPkt = createValidPacket(0x53595331, 4, PKT_COMMAND, STATE_OPERATING, BTN_MASK_UP | BTN_MASK_DOWN);
    rx.processPacket(conflictPkt, 300);
    assert((rx.getRelays() & RELAY_UP) == 0);
    assert((rx.getRelays() & RELAY_DOWN) == 0);

    // 4.4.1 動作中遇 CRC 損壞封包，必須立即阻斷動作繼電器 (防止失控暴衝)
    std::cout << "  - Checking Motion cutoff on CRC error during active drive... ";
    rx.processPacket(upPkt, 310);
    assert((rx.getRelays() & RELAY_UP) != 0); // 動作中
    RemotePacket corruptDrivePkt = createValidPacket(0x53595331, 5, PKT_COMMAND, STATE_OPERATING, BTN_MASK_UP);
    corruptDrivePkt.checksum ^= 0xABCD;
    assert(rx.processPacket(corruptDrivePkt, 320) == false);
    // 動作繼電器必須立即切斷 (不可維持舊的 UP 命令)，但主接觸器保持吸合待命
    assert((rx.getRelays() & RELAY_UP) == 0);
    assert((rx.getRelays() & RELAY_MAIN) != 0);
    std::cout << "PASSED\n";

    // 4.4.2 二段速 (2-Speed) 與 1000ms 煞車保護延遲測試 (手冊 P.16~P.18 規範)
    std::cout << "  - Checking 2-Speed engagement (UP-1 & SPEED_2)... ";
    RemotePacket speed2Pkt = createValidPacket(0x53595331, 6, PKT_COMMAND, STATE_OPERATING, BTN_MASK_UP | BTN_MASK_UP_2);
    rx.processPacket(speed2Pkt, 330);
    assert((rx.getRelays() & RELAY_UP) != 0);
    assert((rx.getRelays() & RELAY_SPEED_2) != 0); // 吸/吸接點模式
    assert(rx.isSpeed2Active() == true);
    std::cout << "PASSED\n";

    std::cout << "  - Checking 1000ms Brake Delay Protection on downshift to Speed 1... ";
    // 由二速降回一速 (在 340ms 時降速)
    rx.processPacket(upPkt, 340);
    // 在 340ms ~ 1340ms 期間，必須處於煞車延遲保護中：一速與二速皆跳開！
    assert(rx.isBrakeDelayActive(340) == true);
    assert((rx.getRelays() & RELAY_BRAKE_DELAY) != 0);
    assert((rx.getRelays() & RELAY_UP) == 0);
    assert((rx.getRelays() & RELAY_SPEED_2) == 0);

    // 時間推進至 800ms (仍在延遲期內)
    rx.processPacket(upPkt, 800);
    assert((rx.getRelays() & RELAY_BRAKE_DELAY) != 0);
    assert((rx.getRelays() & RELAY_UP) == 0);

    // 時間推進至 1350ms (> 1000ms 煞車延遲結束)，一速接點自動平穩再吸住！
    rx.processPacket(upPkt, 1350);
    assert(rx.isBrakeDelayActive(1350) == false);
    assert((rx.getRelays() & RELAY_BRAKE_DELAY) == 0);
    assert((rx.getRelays() & RELAY_UP) != 0);
    assert((rx.getRelays() & RELAY_SPEED_2) == 0);
    std::cout << "PASSED\n";

    // 4.5 衝頂極限開關 (Upper Limit Switch) 防撞保護
    std::cout << "  - Checking Upper Limit Switch protection... ";
    // 極限開關觸發時，禁止上升
    rx.processPacket(upPkt, 1400, /* upperLimitSensor= */ true);
    assert((rx.getRelays() & RELAY_UP) == 0);
    // 但允許下降脫困
    RemotePacket downPkt = createValidPacket(0x53595331, 7, PKT_COMMAND, STATE_OPERATING, BTN_MASK_DOWN);
    rx.processPacket(downPkt, 1450, /* upperLimitSensor= */ true);
    assert((rx.getRelays() & RELAY_DOWN) != 0);
    std::cout << "PASSED\n";

    // 4.6 看門狗超時斷訊安全跳脫 (Watchdog Timeout Fail-safe)
    std::cout << "  - Checking 500ms Watchdog Timeout Fail-Safe... ";
    // 在 1450ms 時有封包，現在時間推進到 2000ms (> 500ms 未收封包)
    rx.tick(2000);
    assert(rx.getState() == RX_STATE_LOST_LINK);
    assert(rx.getRelays() == RELAY_NONE); // 主接觸器與所有繼電器強制釋放
    assert(rx.getWatchdogTrips() == 1);
    std::cout << "PASSED\n";

    // 4.7 緊急停止 (E-STOP) 測試
    std::cout << "  - Checking E-STOP tripping... ";
    // 先重新啟動
    rx.processPacket(startPkt, 2100);
    assert(rx.getState() == RX_STATE_ENGAGED);
    // 送出急停封包
    RemotePacket estopPkt = createValidPacket(0x53595331, 8, PKT_ESTOP, STATE_ESTOP, BTN_MASK_ESTOP);
    rx.processPacket(estopPkt, 2150);
    assert(rx.getState() == RX_STATE_ESTOP);
    assert(rx.getRelays() == RELAY_NONE);
    std::cout << "PASSED\n";

    testTransmitter();

    std::cout << "\n[SUCCESS] All Protocol, Transmitter & Receiver Safety Tests Passed 100%!\n";
    return 0;
}
