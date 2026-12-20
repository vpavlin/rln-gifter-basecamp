#pragma once
// Reading a LEZ v0.4.1 native transfer from the sequencer's answers, to check a mint purchase was
// paid. Plain C++, no network: the module fetches (getTransaction, getBlock) and hands the bytes in.
// Tested in test/mint_test.cpp with transactions captured from the testnet.
//
// The layouts (borsh, from logos-execution-zone v0.4.1):
//   LeeTransaction   u8 tag (0 = Public, 1 = PrivacyPreserving) + body
//   PublicTransaction  TransactionMessage<PublicExecution> + WitnessSet
//     public_context   actors: map<Actor(64), Authority(u8)>, authorized: set<32>, promotions: set<u64>,
//                      private_signers: set<Actor(64)>
//     execution.root   to: Actor {account_id 32, program_account_id 32}, message: Vec<u8>
//     nonces           map<AccountId 32, u128>
//     fee              Option<{payer 32, gas_limit u64, tip u64, max_fee u128}>
//     admission_evidence  Vec<enum {Key(33 bytes), Pda{32, 32}}>
//     witness_set      Vec<{auth_data Vec<u8>, next 33 bytes}>
//   native transfer  root.to = (sender, program 0^32), message = borsh Message::Transfer{to 32, amount u128}
//                    = 0x00 ‖ to ‖ amount (49 bytes)
//   Block            header (id u64, prev 32, hash 32, timestamp u64) + transactions Vec<LeeTransaction>
//                    + receipts Vec<{success u8, fee 64 bytes}> (one per user transaction, in order;
//                    the fee and clock system transactions at the end have none) + bedrock_status u8
//                    (0 Pending, 1 Safe, 2 Finalized).
// A transaction is included even when it reverts (it still pays its fee), so the receipt decides.

#include <array>
#include <cstdint>
#include <string>

namespace leztx {

using Id = std::array<unsigned char, 32>;

struct Transfer {
    bool ok = false;
    std::string why;      // when !ok
    Id from{}, to{};
    // u128 on chain; a mint price fits u64, a larger transfer is clamped (still >= any price).
    uint64_t amount = 0;
};

// The native transfer in a Public transaction's root call.
Transfer readTransfer(const std::string& txBytes);

struct Inclusion {
    bool found = false;        // the transaction's bytes are in the block
    bool parsed = false;       // its position is known (no privacy-preserving tx before it)
    bool success = false;      // its receipt says it executed (or, unparsed: every receipt says so)
    int status = -1;           // bedrock status
    int64_t timestampMs = 0;
    std::string why;
};

Inclusion readInclusion(const std::string& blockBytes, const std::string& txBytes);

// The transaction's id: SHA-256 of its body (the bytes after the tag), hex.
std::string txHash(const std::string& txBytes);

// A LEZ account id: base58 (with or without "Public/") or 64 hex.
bool parseAccount(const std::string& s, Id& out);
std::string base58(const Id& id);

}  // namespace leztx
