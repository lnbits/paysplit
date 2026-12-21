# PaySplit

Split settled incoming payments between different receiving-ready Lightning
wallets on your account and external Lightning addresses or LNURL-pay targets.
This WASM extension builds on [Split Payments](https://github.com/lnbits/splitpayments).
It requires LNbits 1.8.0-rc1 with the APIs in
[dev 1e194543](https://github.com/lnbits/lnbits/commit/1e19454393f2f3b8479ec2decd1e1ff636c20ea8).

## Configuration and fees

Set a maximum incoming payment and approve both watching and background
spending on the source wallet. Keep the per-payment grant conservative.
A configuration with only your own wallets requests the own-wallets policy.
An external recipient requires the external payment policy. Avoid circular
forwarding between wallets, including through external services.

Use up to two decimals for percentages. Each share is calculated in
millisatoshis. PaySplit chooses the largest whole-sat payment that fits
that share including any configured service fee and, for external targets,
the LNbits routing reserve on the outgoing amount. A larger optional minimum
can retain additional funds in the source. For example, with a 500 sat share,
a 1% routing reserve, a 2 sat minimum and a 1% service fee, PaySplit sends
490 sats. Internal wallet transfers skip routing reserves. Shares too small
for one sat after fees are skipped.

Ask your operator for applicable external and internal service fee percentages.
Round up to two decimal places. They default to zero. Core exposes
`utils.fee_reserve` but its [service fee](https://github.com/lnbits/lnbits/blob/1e19454393f2f3b8479ec2decd1e1ff636c20ea8/lnbits/core/services/payments.py#L522-L545)
is separate and the WASM host provides no service fee quote. The budget
ignores any operator cap, so it may leave a surplus. An underestimate or
changed settings may consume other funds in the wallet or prevent payment.
PaySplit cannot lock a balance or cap actual routing fees.

## Checking and resuming transfers

PaySplit commits a permanent receipt claim and every recipient, amount and
destination before preparing invoices. Replaying a receipt never resends funds.
Deleting a configuration retains the history. New rules support ten recipients.
Each transfer needs two wallet calls. Larger existing configurations remain
editable. After ten transfers, or sooner at lower runtime limits, check
**Recent transfers** and **Load older transfers** for untouched shares.

- **Unsent** means PaySplit never dispatched this share. Verify the destination
  and confirm nobody paid it manually. Select **Resume unsent** and confirm the
  original amount. The first request starts a per-user schedule that checks for
  queued shares every minute, including after restarts. It processes one share
  per tick with the original amount, subject to the current background grant.
  Cancel queued transfers before editing the configuration. Reload to see progress.
  Interrupted invoice preparation may leave an unused invoice and an unsent
  share. Check the recipient, source limits and grant before queuing it again.
- **Reserved** means the invoice hash was saved before invoking payment.
  **Unconfirmed** includes ambiguous host errors, such as a lost reply.
  **Pending** means settlement is outstanding. Use **Check payment**. Without
  a checking ID, recovery requires a matching outgoing, tagged debit with the
  transfer ID in its memo, hash, time and amount. This searches up to 1,000
  PaySplit debits since the receipt. PaySplit verifies the core refresh result
  before changing status. No funds are sent by this check.
- If the grant was revoked, review wallet history before reauthorizing
  background payments through **Save**. Reauthorization does not release a
  reservation. When no matching debit can be verified, compare the wallet
  and funding source records for the exact hash, time, amount and transfer ID.
  Keep unresolved shares reserved and ask the operator to reconcile them.
  Older records without a hash require manual investigation. Never send
  replacements until nonpayment is certain.
- **Success** and **failed** are final for this attempt. After a definitive
  failure investigate the cause and handle any replacement separately.

## Upgrade and verification

Version 0.4.0 adds two service fee budgets in storage migration 4. The previous
external reserve becomes the optional minimum. Existing plans retain their
original amounts. Review the new utilities, payment history and user scheduling
permissions. Scheduling does not grant wallet spending access.

Use Python 3.12, Wasmtime 51, WASI SDK 33, wit-bindgen 0.59.0 and Node.js 24.
Set `WASI_SDK_PATH`, `WIT_BINDGEN` and `LNBITS_CORE_PATH`. In a clean checkout
of the linked core run `uv sync --locked`, `npm ci --ignore-scripts` and
`npx playwright install chromium`. From this checkout run

```sh
./dev/build.sh
"$LNBITS_CORE_PATH/.venv/bin/python" -m unittest discover -s dev -p 'test_*.py'
node dev/ui-test.cjs
git archive --prefix=paysplit/ --format=zip -o /tmp/paysplit.zip HEAD config.json manifest.json README.md static storage ui wasm
"$LNBITS_CORE_PATH/.venv/bin/python" dev/host_check.py /tmp/paysplit.zip
"$LNBITS_CORE_PATH/.venv/bin/python" dev/check_upgrade.py /path/to/previous/paysplit.zip /tmp/paysplit.zip
```

The component tests use simulated imports. Host checks use temporary SQLite
storage, FakeWallet and a simulated LNURL provider. Chromium checks desktop
and mobile controls with a simulated parent bridge. Live payment providers
and external recipient interoperability remain unverified.
