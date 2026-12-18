# PaySplit

Configure a percentage for each recipient of settled incoming payments.
Use a Lightning address, an LNURL-pay target, or select a different
receiving-ready Lightning wallet from your own account. Wallet recipients
are stored as `wallet:<id>`. Set a maximum payment and approve the background
spending limit on the source wallet. A configuration with only your own
wallets requests the own-wallets spending policy.

Each share rounds down to whole sats. Use up to two decimal places for
percentages. The default event budget allows 20 wallet calls. Each
external recipient uses one call, and each wallet recipient uses two.
Installations with lower time or call limits may stop earlier.
 The optional fixed reserve subtracts
the specified number of sats from each external share before payment.
Nonpositive shares are skipped. The reserve defaults to zero and is not
a fee quote or a cap on routing fees.

## Checking transfers

PaySplit commits a permanent claim on the incoming payment hash before
spending, together with the destinations and amounts of all unsent shares.
Deleting a configuration preserves that history. Each share changes from
unsent to reserved immediately before dispatch. After an interruption,
review reserved and unconfirmed transfers in wallet history before taking
any manual action. Neither replaying the incoming payment nor
checking an outgoing payment automatically retries it.

The admin page shows the latest 50 transfers for a configured wallet.
Use **Check payment** on pending transfers with a checking ID and payment
hash to ask LNbits for their current status. PaySplit verifies the returned
payment identity and amount before updating the record.

## Verification

The component uses LNbits storage transactions, policy-bound invoices and
payment refresh. It was linked against LNbits dev at
[8cb59c1](https://github.com/lnbits/lnbits/commit/8cb59c1).
Review and approve the updated permissions when upgrading.

Run the component tests with Python 3.12 and Wasmtime 51.0.0. Tests use
mock host imports and make no payments.

```sh
python -m unittest discover -s dev -p 'test_*.py'
```

To rebuild, set `WASI_SDK_PATH` to WASI SDK 33 and `WIT_BINDGEN` to
the wit-bindgen 0.59.0 executable. Run `./dev/build.sh` with Node.js
and npm available, then rerun the tests.


To exercise the real LNbits host, set `LNBITS_CORE_PATH` to the dev checkout
and use its Python environment. The check runs with a temporary SQLite
database, two FakeWallet wallets and outbound connections disabled.

```sh
git archive --prefix=paysplit/ --format=zip -o /tmp/paysplit.zip HEAD
"$LNBITS_CORE_PATH/.venv/bin/python" dev/host_check.py /tmp/paysplit.zip
```
