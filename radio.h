#ifndef RADIO_H
#define RADIO_H

#include <map>
#include <string>
#include <vector>
#include <cstdint>

struct BankFaceAssignment {
    std::map<std::string, uint16_t> faces; // character name -> face code
};

// Parse RADIO.DAT to extract face assignments for VOX banks.
// voxBankOffsets: for each VOX bank index, its byte offset in VOX.DAT
// Returns: map from VOX bank index -> face assignments
std::map<int, BankFaceAssignment> parseRadioFaceAssignments(
    const std::vector<uint8_t> &radioData,
    const std::vector<size_t> &voxBankOffsets);

// Set the global bank face assignments for use during playback
void setRadioFaceAssignments(const std::map<int, BankFaceAssignment> &assignments);

// Get face assignments for a specific bank (or nullptr if none)
const BankFaceAssignment* getRadioFaceAssignment(int bankIndex);

#endif // RADIO_H
