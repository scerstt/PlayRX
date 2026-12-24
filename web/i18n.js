const STORAGE_KEY = 'playrx.language';
const AUTO = 'auto';
const FALLBACK = 'en';
const BASE_URL = new URL('./locale/', import.meta.url);
const boot = globalThis.__playrxI18nBoot;

const i18next = globalThis.i18next;
if (!i18next) throw new Error('i18next is not loaded');
if (boot?.ready) await boot.ready;

async function loadJson(path) {
  const response = await fetch(new URL(path, BASE_URL));
  if (!response.ok) throw new Error(`Could not load ${path}: ${response.status}`);
  return response.json();
}

export const supportedLanguages = boot?.supportedLanguages?.length
  ? boot.supportedLanguages
  : await loadJson('languages.json');
const codes = supportedLanguages.map(language => language.code);
const resources = boot?.resources && Object.keys(boot.resources).length
  ? boot.resources
  : Object.fromEntries(await Promise.all(codes.map(async code => [
      code,
      {translation: await loadJson(`${code}.json`)},
    ])));

function requestLanguages() {
  const list = navigator.languages?.length ? navigator.languages : [navigator.language];
  return list.filter(Boolean).map(tag => tag.replace('_', '-').toLowerCase());
}

export function detectLanguage() {
  const requested = requestLanguages();
  for (const tag of requested) {
    const exact = codes.find(code => code.toLowerCase() === tag);
    if (exact) return exact;
    const base = tag.split('-')[0];
    const related = codes.find(code => code.toLowerCase().split('-')[0] === base);
    if (related) return related;
  }
  return FALLBACK;
}

export function getSavedLanguage() {
  try {
    const saved = localStorage.getItem(STORAGE_KEY);
    return saved === AUTO || codes.includes(saved) ? saved : AUTO;
  } catch {
    return AUTO;
  }
}

export function setLanguagePreference(language) {
  if (language !== AUTO && !codes.includes(language)) return;
  try {
    if (language === AUTO) localStorage.removeItem(STORAGE_KEY);
    else localStorage.setItem(STORAGE_KEY, language);
  } catch {
    return;
  }
  location.reload();
}

function applyDocumentTranslations(root = document) {
  for (const element of root.querySelectorAll('[data-i18n]')) {
    element.textContent = i18next.t(element.dataset.i18n);
  }
  const attributes = [
    ['data-i18n-title', 'title'],
    ['data-i18n-aria-label', 'aria-label'],
    ['data-i18n-placeholder', 'placeholder'],
  ];
  for (const [dataAttribute, targetAttribute] of attributes) {
    for (const element of root.querySelectorAll(`[${dataAttribute}]`)) {
      element.setAttribute(targetAttribute, i18next.t(element.getAttribute(dataAttribute)));
    }
  }
}

const saved = getSavedLanguage();
const language = boot?.language && codes.includes(boot.language)
  ? boot.language
  : saved === AUTO ? detectLanguage() : saved;

if (!i18next.isInitialized) {
  await i18next.init({
    resources,
    lng: language,
    fallbackLng: FALLBACK,
    supportedLngs: codes,
    load: 'currentOnly',
    keySeparator: false,
    nsSeparator: false,
    returnEmptyString: false,
    interpolation: {escapeValue: false},
  });
}

document.documentElement.lang = language;
document.documentElement.style.setProperty('--i18n-timing-note', JSON.stringify(` ${i18next.t('app.settings.timing_only.not_used')}`));
applyDocumentTranslations();
document.documentElement.classList.remove('i18n-pending');

export const i18n = i18next;
export const t = (key, options) => i18next.t(key, options);
export const formatList = items => new Intl.ListFormat(language, {style: 'narrow', type: 'conjunction'}).format(items);
export {AUTO, STORAGE_KEY};
