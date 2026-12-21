;(function () {
  const client = window.createLNbitsExtensionClient({extensionId: 'paysplit'})
  const state = {
    loading: false,
    source: null,
    targets: [],
    wallets: []
  }

  const els = {}

  document.addEventListener('DOMContentLoaded', init)

  async function init() {
    bindElements()
    bindEvents()
    await refresh()
  }

  function bindElements() {
    Object.assign(els, {
      addTargetButton: document.getElementById('addTargetButton'),
      deleteButton: document.getElementById('deleteButton'),
      recipients: document.getElementById('recipients'),
      feeReserve: document.getElementById('feeReserve'),
      serviceFee: document.getElementById('serviceFee'),
      internalFee: document.getElementById('internalFee'),
      recent: document.getElementById('recent'),
      older: document.getElementById('older'),
      resumeDialog: document.getElementById('resumeDialog'),
      resumePrompt: document.getElementById('resumePrompt'),
      deleteDialog: document.getElementById('deleteDialog'),
      enabledInput: document.getElementById('enabledInput'),
      maxAmountInput: document.getElementById('maxAmountInput'),
      notificationDropdown: document.getElementById('notificationDropdown'),
      notificationSummary: document.getElementById('notificationSummary'),
      notificationChannels: Array.from(
        document.querySelectorAll('input[name="notificationChannel"]')
      ),
      refreshButton: document.getElementById('refreshButton'),
      remainingSummary: document.getElementById('remainingSummary'),
      saveButton: document.getElementById('saveButton'),
      statusBox: document.getElementById('statusBox'),
      targetSummary: document.getElementById('targetSummary'),
      targetsBody: document.getElementById('targetsBody'),
      walletSelect: document.getElementById('walletSelect')
    })
  }

  function bindEvents() {
    els.refreshButton.addEventListener('click', refresh)
    els.addTargetButton.addEventListener('click', () => {
      state.targets.push(emptyTarget())
      renderTargets()
    })
    els.saveButton.addEventListener('click', save)
    els.deleteButton.addEventListener('click', () => {
      if (!selectedWalletId()) return
      els.deleteDialog.returnValue = 'cancel'
      els.deleteDialog.showModal()
    })
    for (const button of els.deleteDialog.querySelectorAll('button')) {
      button.addEventListener('click', () => els.deleteDialog.close(button.value))
    }
    els.deleteDialog.addEventListener('close', () => {
      if (els.deleteDialog.returnValue === 'delete') removeSource()
    })
    for (const button of els.resumeDialog.querySelectorAll('button')) {
      button.addEventListener('click', () => els.resumeDialog.close(button.value))
    }
    els.walletSelect.addEventListener('change', loadSelectedSource)
    els.targetsBody.addEventListener('input', onTargetInput)
    els.targetsBody.addEventListener('click', onTargetClick)
    els.notificationDropdown.addEventListener('change', updateNotificationSummary)
    document.addEventListener('click', event => {
      if (!els.notificationDropdown.contains(event.target)) {
        els.notificationDropdown.open = false
      }
    })
    els.notificationDropdown.addEventListener('keydown', event => {
      if (event.key === 'Escape') {
        els.notificationDropdown.open = false
        els.notificationDropdown.querySelector('summary').focus()
      }
    })
  }

  async function refresh() {
    setLoading(true)
    try {
      const data = await client.listWallets()
      state.wallets = Array.isArray(data?.wallets) ? data.wallets.filter(w => w.recipient) : []
      renderWalletOptions()
      await loadSelectedSource()
      setStatus('Wallets refreshed.', 'positive')
    } catch (error) {
      setStatus(error.message || String(error), 'negative')
      await client.notify('negative', error)
    } finally {
      setLoading(false)
    }
  }

  function renderWalletOptions() {
    els.walletSelect.innerHTML = ''
    for (const wallet of state.wallets) {
      const option = document.createElement('option')
      option.value = wallet.id
      option.textContent = wallet.name || wallet.id
      els.walletSelect.appendChild(option)
    }
  }

  async function loadSelectedSource() {
    const walletId = selectedWalletId()
    els.recent.replaceChildren()
    els.older.hidden = true
    els.recipients.replaceChildren()
    for (const wallet of state.wallets) {
      if (wallet.id === walletId || !wallet.recipient) continue
      const option = document.createElement('option')
      option.value = 'wallet:' + wallet.id
      option.label = wallet.name || wallet.id
      els.recipients.append(option)
    }
    if (!walletId) {
      state.source = null
      state.targets = []
      renderSource()
      renderTargets()
      return
    }

    setLoading(true)
    try {
      state.source = null
      state.targets = []
      renderSource()
      renderTargets()
      const data = await client.getSource(walletId)
      if (walletId !== selectedWalletId()) return
      renderRecent(data?.recent || [])
      state.source = data?.source || null
      state.targets = Array.isArray(data?.targets) ? data.targets : []
      state.savedTargets = state.targets.length
      if (!state.targets.length) {
        state.targets = [emptyTarget()]
      }
      renderSource()
      renderTargets()
    } catch (error) {
      setStatus(error.message || String(error), 'negative')
      await client.notify('negative', error)
    } finally {
      setLoading(false)
    }
  }

  function renderRecent(rows) {
    const wallet = selectedWalletId()
    els.recent.replaceChildren()
    els.older.hidden = !rows.length || rows.length % 50 !== 0
    els.older.onclick = async () => {
      els.older.disabled = true
      try {
        const data = await client.getSource(wallet, rows.length)
        if (wallet === selectedWalletId()) {
          renderRecent(rows.concat(data.recent))
          if (!data.recent.length) els.older.hidden = true
        }
      } catch (error) {
        setStatus(error.message, 'negative')
      } finally {
        els.older.disabled = false
      }
    }
    for (const row of rows) {
      const item = document.createElement('p')
      item.textContent = `${row.amount_sat} sats · ${row.status} · ${row.destination || row.target_id}` +
        ` · Transfer ${row.id} · Receipt ${row.source_payment_hash}` +
        (row.target_payment_hash ? ` · Payment ${row.target_payment_hash}` : '') + ' '
      const check = ['pending', 'reserved', 'unconfirmed'].includes(row.status) &&
        row.target_payment_hash
      const cancel = row.status === 'queued'
      if (check || cancel || row.status === 'unsent') {
        const button = document.createElement('button')
        button.type = 'button'
        button.className = 'paysplit-button'
        button.textContent = check ? 'Check payment' : cancel ? 'Cancel queued payment' : 'Resume unsent'
        button.addEventListener('click', async () => {
          button.disabled = true
          try {
            if (!check && !cancel) {
              els.resumePrompt.textContent = `Send ${row.amount_sat} sats to ${row.destination}? ` +
                'This uses the original amount and starts a recovery schedule. ' +
                'Confirm you have not already paid this share manually.'
              els.resumeDialog.returnValue = 'cancel'
              els.resumeDialog.showModal()
              await new Promise(resolve => els.resumeDialog.addEventListener('close', resolve, {once: true}))
              if (els.resumeDialog.returnValue !== 'resume' || !item.isConnected) return
            }
            const result = check ? await client.refreshSplit(row.id) : await client.resumeSplit(row.id, cancel)
            row.status = result.status
            if (item.isConnected) {
              setStatus(`Transfer ${row.id} · ${row.status}`, 'info')
              renderRecent(rows)
            }
          } catch (error) {
            setStatus(error.message || String(error), 'negative')
          } finally {
            button.disabled = false
          }
        })
        item.append(button)
      }
      els.recent.append(item)
    }
  }

  function renderSource() {
    els.feeReserve.value = state.source?.fee_reserve_sat || 0
    els.serviceFee.value = (state.source?.service_fee_bps || 0) / 100
    els.internalFee.value = (state.source?.internal_fee_bps || 0) / 100
    els.enabledInput.checked = state.source?.enabled !== false
    els.maxAmountInput.value = state.source?.max_amount || ''
    const channels = state.source?.notification_channels || []
    for (const input of els.notificationChannels) {
      input.checked = channels.includes(input.value)
    }
    els.notificationDropdown.open = false
    updateNotificationSummary()
  }

  function updateNotificationSummary() {
    els.notificationSummary.textContent =
      els.notificationChannels
        .filter(input => input.checked)
        .map(input => input.parentElement.textContent.trim())
        .join(', ') || 'None'
  }

  function renderTargets() {
    els.targetsBody.innerHTML = ''
    for (const [index, target] of state.targets.entries()) {
      const row = document.createElement('tr')
      row.dataset.index = String(index)
      row.innerHTML = `
        <td>
          <input
            class="target-alias"
            value="${htmlAttr(target.alias || '')}"
            placeholder="Platform, savings, team..."
          />
        </td>
        <td>
          <input
            class="target-lnurl"
            list="recipients"
            value="${htmlAttr(target.lnurl || '')}"
            placeholder="Select a wallet or enter an address"
          />
        </td>
        <td>
          <input
            class="target-percent"
            type="number"
            min="0.01"
            max="100"
            step="0.01"
            value="${htmlAttr(target.percent || '')}"
          />
        </td>
        <td>
          <button class="paysplit-icon-button target-remove" type="button">
            <span class="material-icons">delete</span>
          </button>
        </td>
      `
      els.targetsBody.appendChild(row)
    }
    updateSummary()
  }

  function onTargetInput(event) {
    const row = event.target.closest('tr')
    if (!row) return

    const index = Number(row.dataset.index)
    const target = state.targets[index]
    if (!target) return

    target.alias = row.querySelector('.target-alias').value.trim()
    target.lnurl = row.querySelector('.target-lnurl').value.trim()
    target.percent = numericValue(row.querySelector('.target-percent').value)
    updateSummary()
  }

  function onTargetClick(event) {
    const removeButton = event.target.closest('.target-remove')
    if (!removeButton) return

    const row = removeButton.closest('tr')
    const index = Number(row.dataset.index)
    state.targets.splice(index, 1)
    if (!state.targets.length) {
      state.targets.push(emptyTarget())
    }
    renderTargets()
  }

  async function save() {
    const wallet = selectedWallet()
    if (!wallet) {
      setStatus('Select a wallet first.', 'negative')
      return
    }

    const payload = collectPayload(wallet)
    const validationError = validatePayload(payload)
    if (validationError) {
      setStatus(validationError, 'negative')
      return
    }

    setLoading(true)
    try {
      await client.requestWalletPaymentWatchPermission({
        walletId: wallet.id
      })
      await client.requestBackgroundPaymentPermission({
        walletId: wallet.id,
        maxAmount: payload.maxAmount || 1000,
        destinationPolicy: payload.targets.every(t => t.lnurl.startsWith('wallet:'))
          ? 'own_wallets_only' : 'external_allowed'
      })
      const data = await client.saveSource(payload)
      state.source = data?.source || null
      state.targets = Array.isArray(data?.targets) ? data.targets : []
      state.savedTargets = state.targets.length
      renderSource()
      renderTargets()
      setStatus('PaySplit configuration saved.', 'positive')
      await client.notify('positive', 'PaySplit configuration saved.')
    } catch (error) {
      setStatus(error.message || String(error), 'negative')
      await client.notify('negative', error)
    } finally {
      setLoading(false)
    }
  }

  async function removeSource() {
    const walletId = selectedWalletId()
    if (!walletId) return

    setLoading(true)
    try {
      await client.deleteSource(walletId)
      state.source = null
      state.targets = [emptyTarget()]
      renderSource()
      renderTargets()
      setStatus('PaySplit configuration deleted.', 'positive')
      await client.notify('positive', 'PaySplit configuration deleted.')
    } catch (error) {
      setStatus(error.message || String(error), 'negative')
      await client.notify('negative', error)
    } finally {
      setLoading(false)
    }
  }

  function selectedWalletId() {
    return els.walletSelect.value
  }

  function selectedWallet() {
    const walletId = selectedWalletId()
    return state.wallets.find(wallet => wallet.id === walletId) || null
  }

  function collectPayload(wallet) {
    const targets = state.targets
      .map(target => ({
        id: target.id || '',
        alias: String(target.alias || '').trim(),
        lnurl: String(target.lnurl || '').trim(),
        percent: numericValue(target.percent)
      }))
      .filter(target => target.alias || target.lnurl || target.percent)

    return {
      enabled: Boolean(els.enabledInput.checked),
      maxAmount: Number(els.maxAmountInput.value),
      feeReserveSat: Number(els.feeReserve.value),
      serviceFeeBps: Math.round(Number(els.serviceFee.value) * 100),
      internalFeeBps: Math.round(Number(els.internalFee.value) * 100),
      notificationChannels: els.notificationChannels
        .filter(input => input.checked)
        .map(input => input.value),
      targets,
      walletId: wallet.id,
      walletName: wallet.name || wallet.id
    }
  }

  function validatePayload(payload) {
    if (!Number.isSafeInteger(payload.maxAmount) || payload.maxAmount < 0) {
      return 'Use a nonnegative whole-sat maximum.'
    }
    if (!Number.isSafeInteger(payload.feeReserveSat) || payload.feeReserveSat < 0) {
      return 'Use a nonnegative whole-sat fee reserve.'
    }
    if (!els.serviceFee.validity.valid || !els.internalFee.validity.valid) {
      return 'Use service percentages from 0 to 100 with at most two decimals.'
    }
    if (!payload.walletId) return 'Select a source wallet.'
    let total = 0
    if (payload.targets.length > Math.max(10, state.savedTargets || 0)) {
      return 'Use up to 10 targets. Invoice preparation and payment each use one wallet call.'
    }
    for (const target of payload.targets) {
      if (!target.alias) return 'Each target needs an alias.'
      if (!looksLikeLnurlTarget(target.lnurl)) {
        return 'Select a wallet or enter a Lightning address or LNURL-pay target.'
      }
      if (target.percent < 0.01 || target.percent > 100 ||
          Math.abs(target.percent * 100 - Math.round(target.percent * 100)) > 0.000001) {
        return 'Use percentages from 0.01 to 100 with at most two decimals.'
      }
      total += Math.round(target.percent * 100)
    }
    if (total > 10000) return 'Total split percentage cannot exceed 100.'
    return ''
  }

  function looksLikeLnurlTarget(value) {
    const text = String(value || '').trim()
    return (
      /^wallet:[A-Za-z0-9_-]+$/.test(text) ||
      text.includes('@') ||
      text.toLowerCase().startsWith('lnurl') ||
      text.toLowerCase().startsWith('lightning:')
    )
  }

  function updateSummary() {
    const total = state.targets.reduce(
      (sum, target) => sum + numericValue(target.percent),
      0
    )
    const remaining = Math.max(0, 100 - total)
    els.targetSummary.textContent = `${total}% configured`
    els.remainingSummary.textContent = `${remaining}% remains in source wallet`
    els.targetSummary.classList.toggle('negative', total > 100)
  }

  function emptyTarget() {
    return {
      alias: '',
      id: '',
      lnurl: '',
      percent: ''
    }
  }

  function numericValue(value) {
    const number = Number(value)
    return Number.isFinite(number) && number > 0 ? number : 0
  }

  function setLoading(loading) {
    state.loading = loading
    els.walletSelect.disabled = loading
    els.saveButton.disabled = loading
    els.deleteButton.disabled = loading
    els.refreshButton.disabled = loading
    els.addTargetButton.disabled = loading
  }

  function setStatus(message, level) {
    els.statusBox.hidden = !message
    els.statusBox.textContent = message || ''
    els.statusBox.dataset.level = level || 'info'
  }

  function htmlAttr(value) {
    return String(value)
      .replace(/&/g, '&amp;')
      .replace(/"/g, '&quot;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
  }
})()
