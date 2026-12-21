# PaySplit 0.4.0 development prerelease

[PaySplit](https://github.com/lnbits/splitpayments) now budgets routing fees
on each external payment and accepts separate external and internal service
fee rates. Review your operator's rates before enabling splits. The previous
reserve becomes a minimum. This budget cannot guarantee fees or wallet balance.

Recover untouched shares individually using **Resume unsent**. Only the
original recipient and amount are eligible. Payment checks reconcile pending
and interrupted transfers without sending funds. Leave ambiguous transfers
reserved. Check older receipts without a hash manually.

Migration 4 preserves existing plans and adds service rates defaulting to zero.
Approve basic utilities, wallet payment history and a per-user recovery schedule
in addition to existing per-wallet grants. The schedule starts on the first
recovery request. Ten transfers fit the default wallet call budget. Larger
legacy batches need manual continuation.

Requires LNbits 1.8.0-rc1 with the APIs in [dev 1e194543](https://github.com/lnbits/lnbits/commit/1e19454393f2f3b8479ec2decd1e1ff636c20ea8).
Earlier builds with the same version may lack required APIs. Verify the ZIP
against SHA256SUMS before installing. Testing used FakeWallet and simulated
LNURL providers. Live payments remain unverified.
