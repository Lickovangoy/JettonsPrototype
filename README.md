# Jettons for Telegram Desktop

Hover over `$REDO` in a chat to see its price and chart. Click the ticker to open a GRAM → REDO swap with the pair already selected. The conversation stays behind the wallet, so closing it takes you straight back to the message.

This is an independent C++ and Qt prototype built into [Telegram Desktop](https://github.com/telegramdesktop/tdesktop). It uses the desktop client's own chat, wallet and animation components. The development build was compiled and linked on Windows x64.

## Try it

1. **In a chat**, hover over a supported cashtag or TON token address. Switch between the day, week and month views. Click a resolved token to open Swap.
2. **In Swap**, enter an amount and compare available routes. Change the pair or slippage and watch the quote update.
3. **In Money → Tokens**, inspect balances and open a token to change the chart period.
4. **In Money → Send**, choose a contact first. Click GRAM next to the amount, switch to USDT and click the balance to fill the maximum.
5. **In Transactions**, open a USDT transfer to replay the animated receipt. Swaps show both sides of the exchange.

> **Live funds.** For a read-only walkthrough, stop before pressing **Swap** or **Send**. These actions can submit real transactions. Direct USDT sends to contacts have no second confirmation. Wallet unlock may still be required. Use a separate test account for evaluation.

## How it works

The client resolves tickers to token contracts, caches prices and charts, and builds swap messages locally. Available quotes depend on external market services and liquidity. The USDT picker uses a [pinned token contract](Telegram/SourceFiles/wallet/wallet_market.h). The USDT receipt in the send window waits for a successful, finalized transfer matching the token, recipient, amount and query ID. The swap button animation indicates submission. Settlement can be checked in Transactions.

| Area | Start reading |
| --- | --- |
| Chat hover, ticker lookup and click handling | [Token card](Telegram/SourceFiles/history/view/history_view_token_card.cpp) · [Click handlers](Telegram/SourceFiles/core/click_handler_types.cpp) |
| Balances, charts and transaction history | [Tokens tab](Telegram/SourceFiles/wallet/wallet_jettons.cpp) · [Market data](Telegram/SourceFiles/wallet/wallet_market.cpp) |
| Quotes, routing and message construction | [Swap UI](Telegram/SourceFiles/wallet/wallet_swap.cpp) · [Routes](Telegram/SourceFiles/wallet/wallet_swap_routes.cpp) · [Payloads](Telegram/SourceFiles/wallet/wallet_swap_payloads.cpp) |
| Contact transfers and receipts | [Amount field](Telegram/SourceFiles/wallet/wallet_amount_field.cpp) · [UsdtSendBox and SetupUsdtReceipt](Telegram/SourceFiles/wallet/wallet_content.cpp) · [Gem animation](Telegram/Resources/art/usdt-gem.tgs) |

## Build on Windows x64

Follow the [Windows prerequisites](docs/building-win.md) and obtain your own [Telegram API credentials](docs/api_credentials.md). In the configured Visual Studio terminal, run the following from your build directory. Replace both placeholders with local values.

```bat
git clone --recursive https://github.com/Lickovangoy/JettonsPrototype.git tdesktop
tdesktop\Telegram\build\prepare\win.bat
cd tdesktop\Telegram
configure.bat x64 -D TDESKTOP_API_ID=YOUR_API_ID -D TDESKTOP_API_HASH=YOUR_API_HASH
```

Open `tdesktop\out\Telegram.slnx` from the build directory and build the **Telegram** target. Use a recursive clone to fetch the pinned submodules. The GitHub source ZIP omits them.

## Offline checks

Run `bash scripts/check-payloads.sh` from the repository root with a C++20 compiler. These standalone tests check jetton transfer fields and Teledex message hashes without login, network access, signing or a funded wallet.

[License](LICENSE) · [Telegram Desktop notices](LEGAL)
