#ifndef TRANSMITTER_H
#define TRANSMITTER_H

#include <stdint.h>
#include "protocol.h"

// ==========================================
// 發射端安全引擎 (Transmitter Safety Engine)
// 不依賴 Arduino，可於 PC 端直接單元測試
// ==========================================

// 對向互鎖：相反方向同時按下時，兩者皆無效 (雙向全斷)
inline uint16_t applyInterlock(uint16_t rawMask, bool& interlockError) {
    static const uint16_t pairs[3] = {
        BTN_MASK_UP | BTN_MASK_DOWN,
        BTN_MASK_EAST | BTN_MASK_WEST,
        BTN_MASK_NORTH | BTN_MASK_SOUTH
    };
    interlockError = false;
    for (uint8_t i = 0; i < 3; i++) {
        if ((rawMask & pairs[i]) == pairs[i]) {
            interlockError = true;
            rawMask &= (uint16_t)~pairs[i];
        }
    }
    return rawMask;
}

// 單向延遲濾波：危險方向延遲確認，安全方向立即生效
// - 一般按鍵：按下須穩定 debounceMs，放開立即生效
// - 急停：觸發立即生效，復歸須穩定 debounceMs
class SafeDebouncer {
public:
    // 開機時視為「作用中」，須先看到實際放開才算放開
    explicit SafeDebouncer(bool delayedLevel) : m_delayed(delayedLevel), m_stable(true), m_pending(false), m_since(0) {}

    bool update(bool raw, uint32_t nowMs, uint32_t debounceMs) {
        if (raw != m_delayed) {
            m_stable = raw;
            m_pending = false;
        } else if (m_stable != raw) {
            if (!m_pending) {
                m_pending = true;
                m_since = nowMs;
            } else if (nowMs - m_since >= debounceMs) {
                m_stable = raw;
                m_pending = false;
            }
        }
        return m_stable;
    }

private:
    bool m_delayed;
    bool m_stable;
    bool m_pending;
    uint32_t m_since;
};

class TransmitterEngine {
public:
    static const uint8_t LATCH_PACKETS = 3; // 急停與 START 至少送出的封包數
    static const uint8_t KEY_COUNT = 8;     // bit0~bit7: 6 方向 + START + HORN

    TransmitterEngine(uint32_t debounceMs, uint32_t heartbeatMs, uint32_t activeMs)
        : m_debounceMs(debounceMs), m_heartbeatMs(heartbeatMs), m_activeMs(activeMs),
          m_estop(false),
          m_keys{SafeDebouncer(true), SafeDebouncer(true), SafeDebouncer(true), SafeDebouncer(true),
                 SafeDebouncer(true), SafeDebouncer(true), SafeDebouncer(true), SafeDebouncer(true)},
          m_state(STATE_STANDBY), m_keyMask(BTN_MASK_NONE), m_txMask(BTN_MASK_NONE),
          m_prevStart(true), m_startBlocked(false), m_interlockError(false),
          m_estopOwed(0), m_startOwed(0), m_urgent(false), m_lastTxMs(0) {}

    // rawKeys: 按鍵原始遮罩 (bit0~bit7)；estopOpen: 急停迴路斷開 (拍下或斷線)
    void update(uint16_t rawKeys, bool estopOpen, uint32_t nowMs) {
        uint16_t keys = BTN_MASK_NONE;
        for (uint8_t i = 0; i < KEY_COUNT; i++) {
            const uint16_t bit = (uint16_t)(1u << i);
            if (m_keys[i].update((rawKeys & bit) != 0, nowMs, m_debounceMs)) keys |= bit;
        }
        m_keyMask = keys;

        const bool start = (keys & BTN_MASK_START) != 0;
        const bool startEdge = start && !m_prevStart;
        m_prevStart = start;
        const bool motionHeld = (keys & BTN_MASK_MOTION) != 0;
        if (!start) m_startBlocked = false;

        const uint16_t safe = applyInterlock(keys, m_interlockError);
        const uint16_t previousMask = m_txMask;

        if (m_estop.update(estopOpen, nowMs, m_debounceMs)) {
            m_estopOwed = LATCH_PACKETS;
            m_startOwed = 0;
        }
        if (m_estopOwed > 0) {
            // 即使已復歸，仍須送完鎖存的急停封包才離開 ESTOP
            m_state = STATE_ESTOP;
            m_txMask = BTN_MASK_ESTOP;
        } else {
            if (m_state == STATE_ESTOP) m_state = STATE_STANDBY; // 復歸後須重按 START

            // START 須為新按下，且所有方向鍵已放開
            if (startEdge) {
                if (motionHeld) {
                    m_startBlocked = true;
                } else {
                    m_startOwed = LATCH_PACKETS;
                    if (m_state == STATE_STANDBY) m_state = STATE_ARMED;
                }
            }

            if (m_state == STATE_STANDBY) {
                m_txMask = BTN_MASK_NONE; // 未啟動不送任何動作
            } else {
                const uint16_t out = safe & (BTN_MASK_MOTION | BTN_MASK_HORN);
                m_state = m_interlockError ? STATE_ERROR : (out ? STATE_OPERATING : STATE_ARMED);
                // START 封包不夾帶動作，確保接收機在無動作下吸合
                m_txMask = m_startOwed ? (uint16_t)(BTN_MASK_START | (safe & BTN_MASK_HORN)) : out;
            }
        }
        if (m_txMask != previousMask) m_urgent = true; // 命令改變 (含放開) 立即發送
    }

    bool isTxDue(uint32_t nowMs) const {
        const bool fast = m_state == STATE_ESTOP || m_state == STATE_OPERATING || m_startOwed > 0;
        return m_urgent || nowMs - m_lastTxMs >= (fast ? m_activeMs : m_heartbeatMs);
    }

    void onTransmitted(uint32_t nowMs) {
        m_lastTxMs = nowMs;
        m_urgent = false;
        if (m_estopOwed > 0) m_estopOwed--;
        else if (m_startOwed > 0) m_startOwed--;
    }

    SystemState getState() const { return m_state; }
    uint16_t getTxMask() const { return m_txMask; }
    uint16_t getKeyMask() const { return m_keyMask; }
    PacketType getPacketType() const {
        if (m_state == STATE_ESTOP) return PKT_ESTOP;
        return m_state == STATE_OPERATING ? PKT_COMMAND : PKT_HEARTBEAT;
    }
    bool hasInterlockError() const { return m_interlockError; }
    bool isStartBlocked() const { return m_startBlocked; }

private:
    uint32_t m_debounceMs;
    uint32_t m_heartbeatMs;
    uint32_t m_activeMs;
    SafeDebouncer m_estop;
    SafeDebouncer m_keys[KEY_COUNT];
    SystemState m_state;
    uint16_t m_keyMask;
    uint16_t m_txMask;
    bool m_prevStart;
    bool m_startBlocked;
    bool m_interlockError;
    uint8_t m_estopOwed;
    uint8_t m_startOwed;
    bool m_urgent;
    uint32_t m_lastTxMs;
};

#endif // TRANSMITTER_H
