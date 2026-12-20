export function initializeTheme(storageKey) {
  const root = document.documentElement
  const button = document.getElementById('theme')
  const system = matchMedia('(prefers-color-scheme: dark)')
  const current = () => root.dataset.theme || (system.matches ? 'dark' : 'light')
  const update = () => button.setAttribute('aria-pressed', String(current() === 'dark'))

  let storage
  try {
    storage = window.localStorage
  } catch (error) {
    if (error.name !== 'SecurityError') throw error
  }
  const saved = storage?.getItem(storageKey)
  if (saved) root.dataset.theme = saved
  update()
  system.addEventListener('change', update)
  button.onclick = () => {
    root.dataset.theme = current() === 'dark' ? 'light' : 'dark'
    update()
    storage?.setItem(storageKey, root.dataset.theme)
  }
}
