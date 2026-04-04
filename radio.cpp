#include "radio.h"
#include "vox.h"

#include <cstdio>
#include <algorithm>

// ── Global state ──

static std::map<int, BankFaceAssignment> g_bankFaceAssignments;

void setRadioFaceAssignments(const std::map<int, BankFaceAssignment> &assignments) {
    g_bankFaceAssignments = assignments;
}

const BankFaceAssignment* getRadioFaceAssignment(int bankIndex) {
    auto it = g_bankFaceAssignments.find(bankIndex);
    if (it != g_bankFaceAssignments.end() && !it->second.faces.empty())
        return &it->second;
    return nullptr;
}

// ── GCL character code -> name ──

static std::string resolveGclCharaName(uint16_t code) {
    switch (code) {
    case 0x21ca: return "SNAKE";
    case 0x6588: return "CAMPBELL";
    case 0x9475: return "NAOMI";
    case 0x95f2: return "MERYL";
    case 0x3d2c: return "OTACON";
    case 0x6c22: return "MILLER";
    case 0x33af: return "NASTASHA";
    case 0xd78a: return "MEYLING";
    case 0x7c90: return "NOISY";
    case 0xfb95: return "JIMHOUSEMA";
    case 0x7982: return "NINJA";
    case 0x962c: return "WOLF";
    default: return "";
    }
}

// ── GCL command opcodes ──

static const uint8_t GCL_MARKER = 0xFF;
static const uint8_t GCL_TALK   = 0x01;
static const uint8_t GCL_VOICE  = 0x02;
static const uint8_t GCL_ANIM   = 0x03;

// Proximity window (bytes) to associate FACE commands with VOICE commands
static const int PROXIMITY = 8192;

struct FaceCmd {
    size_t pos;
    std::string charaName;
    uint16_t faceCode;
};

struct VoiceCmd {
    size_t pos;
    int bankIndex; // resolved VOX bank index, or -1 if unknown
};

std::map<int, BankFaceAssignment> parseRadioFaceAssignments(
    const std::vector<uint8_t> &radioData,
    const std::vector<size_t> &voxBankOffsets)
{
    std::map<int, BankFaceAssignment> result;

    if (radioData.empty() || voxBankOffsets.empty())
        return result;

    // Build reverse lookup: sector number -> bank index
    std::map<uint32_t, int> sectorToBankIndex;
    for (int i = 0; i < (int)voxBankOffsets.size(); i++) {
        uint32_t sector = (uint32_t)(voxBankOffsets[i] / 2048);
        sectorToBankIndex[sector] = i;
    }

    // Scan for GCL commands
    std::vector<FaceCmd> faceCmds;
    std::vector<VoiceCmd> voiceCmds;

    for (size_t i = 0; i + 4 < radioData.size(); i++) {
        if (radioData[i] != GCL_MARKER)
            continue;

        uint8_t opcode = radioData[i + 1];
        uint16_t size = ((uint16_t)radioData[i + 2] << 8) | radioData[i + 3];

        // size includes the 2 size bytes themselves, so payload starts at i+4
        // and total command length is 2 (marker+opcode) + size
        if (size < 2) continue;
        size_t cmdEnd = i + 2 + size;
        if (cmdEnd > radioData.size()) continue;

        size_t dataOff = i + 4; // payload start (after marker, opcode, size_hi, size_lo)
        int payloadLen = (int)size - 2;

        if (opcode == GCL_ANIM && payloadLen >= 4) {
            // ANIM: chara_code(2 bytes BE), face_code(2 bytes BE)
            uint16_t charaCode = ((uint16_t)radioData[dataOff] << 8) | radioData[dataOff + 1];
            uint16_t faceCode  = ((uint16_t)radioData[dataOff + 2] << 8) | radioData[dataOff + 3];
            std::string name = resolveGclCharaName(charaCode);
            if (!name.empty()) {
                faceCmds.push_back({i, name, faceCode});
            }
        }
        else if (opcode == GCL_TALK && payloadLen >= 6) {
            // TALK: chara_code(2 bytes BE), face_code(2 bytes BE), unk(2 bytes BE)
            uint16_t charaCode = ((uint16_t)radioData[dataOff] << 8) | radioData[dataOff + 1];
            uint16_t faceCode  = ((uint16_t)radioData[dataOff + 2] << 8) | radioData[dataOff + 3];
            std::string name = resolveGclCharaName(charaCode);
            if (!name.empty()) {
                faceCmds.push_back({i, name, faceCode});
            }
        }
        else if (opcode == GCL_VOICE && payloadLen >= 4) {
            // VOICE: 4-byte BE sector number
            uint32_t sector = ((uint32_t)radioData[dataOff] << 24) |
                              ((uint32_t)radioData[dataOff + 1] << 16) |
                              ((uint32_t)radioData[dataOff + 2] << 8) |
                              (uint32_t)radioData[dataOff + 3];
            int bankIdx = -1;
            auto it = sectorToBankIndex.find(sector);
            if (it != sectorToBankIndex.end())
                bankIdx = it->second;
            voiceCmds.push_back({i, bankIdx});
        }
    }

    // For each VOICE command, find all FACE commands within PROXIMITY bytes
    for (auto &vc : voiceCmds) {
        if (vc.bankIndex < 0) continue;

        BankFaceAssignment assignment;
        for (auto &fc : faceCmds) {
            size_t dist = (fc.pos > vc.pos) ? (fc.pos - vc.pos) : (vc.pos - fc.pos);
            if (dist <= (size_t)PROXIMITY) {
                // If this character already has an assignment for this bank,
                // prefer the one closest to the VOICE command
                auto existing = assignment.faces.find(fc.charaName);
                if (existing == assignment.faces.end()) {
                    assignment.faces[fc.charaName] = fc.faceCode;
                }
                // If there's already one, keep the first (closest scan order is fine)
            }
        }

        if (!assignment.faces.empty()) {
            // Merge with any existing assignment for this bank
            auto &existing = result[vc.bankIndex];
            for (auto &[name, code] : assignment.faces) {
                if (existing.faces.find(name) == existing.faces.end())
                    existing.faces[name] = code;
            }
        }
    }

    fprintf(stderr, "RADIO.DAT: mapped %zu VOX banks to exact face codes "
            "(from %zu VOICE and %zu FACE commands)\n",
            result.size(), voiceCmds.size(), faceCmds.size());

    return result;
}
