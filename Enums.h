
#ifndef NF_TX_CORE_ENUMS_H
#define NF_TX_CORE_ENUMS_H

//! Enum for the transaction type
enum TransactionType {
    crypto_purchase,
    supercharger_deposit,
    rewards_platform_deposit_credited,
    supercharger_reward_to_app_credited,
    viban_purchase,
    crypto_earn_program_created,
    crypto_earn_interest_paid,
    supercharger_withdrawal,
    lockup_lock,
    crypto_withdrawal,
    crypto_deposit,
    crypto_transfer,
    referral_card_cashback,
    reimbursement,
    card_cashback_reverted,
    crypto_earn_program_withdrawn,
    admin_wallet_credited,
    crypto_wallet_swap_credited,
    crypto_wallet_swap_debited,
    dust_conversion_credited,
    dust_conversion_debited,
    crypto_viban_exchange,
    crypto_airdrop_credited,
    crypto_bounty_credited,
    crypto_gift_received,
    STRING, //for Card and unknown things
    NONE,
    // The ordinal is saved: new kinds are appended here, never inserted above.
    // A stock split adds shares at no cost (not a reward, not income).
    stock_split
};

//! The highest TransactionType ordinal (range checks on stored ordinals).
inline constexpr int kLastTransactionType = static_cast<int>(stock_split);

//! Enum for the different modes
enum Mode {
    CDC,
    Card,
    Default,
    Custom,
    Kraken,
    BlockPit,
    // The ordinal IS the contract: the Kotlin side and the tester pass
    // plain ints, so new modes can only be appended at the tail (never
    // reordered or inserted).
    CurveCard,
    // The app's own CSV export (v2 = a full restore, v1 = its balance sheet)
    OwnExport,
    // Trade Republic's account statement (the PDF's text, content order)
    TradeRepublic,
    // flatex's trade confirmations (one order per PDF, the text in content order)
    Flatex,
    // Bitpanda's own transaction export (CSV)
    BitpandaCsv
};


#endif //NF_TX_CORE_ENUMS_H
