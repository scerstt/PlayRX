(function () {
  var STORAGE_KEY = 'playrx.language';
  var AUTO = 'auto';
  var FALLBACK = 'en';
  var script = document.currentScript;
  var baseUrl = new URL('./locale/', script && script.src ? script.src : location.href);
  var root = document.documentElement;
  root.classList.add('i18n-pending');
  var state = {
    supportedLanguages: [],
    resources: {},
    language: FALLBACK,
    ready: null,
  };

  function loadJson(name) {
    return fetch(new URL(name, baseUrl)).then(function (response) {
      if (!response.ok) throw new Error('Could not load ' + name + ': ' + response.status);
      return response.json();
    });
  }

  function detectLanguage(codes) {
    var list = navigator.languages && navigator.languages.length ? navigator.languages : [navigator.language];
    for (var i = 0; i < list.length; i++) {
      var tag = list[i];
      if (!tag) continue;
      tag = String(tag).replace('_', '-').toLowerCase();
      for (var j = 0; j < codes.length; j++) {
        if (codes[j].toLowerCase() === tag) return codes[j];
      }
      var base = tag.split('-')[0];
      for (var k = 0; k < codes.length; k++) {
        if (codes[k].toLowerCase().split('-')[0] === base) return codes[k];
      }
    }
    return FALLBACK;
  }

  function chooseLanguage(codes) {
    try {
      var saved = localStorage.getItem(STORAGE_KEY);
      if (saved === AUTO || codes.indexOf(saved) !== -1) {
        return saved === AUTO ? detectLanguage(codes) : saved;
      }
    } catch (error) {}
    return detectLanguage(codes);
  }

  function applyDocument(root) {
    root = root || document;
    var i18next = globalThis.i18next;
    if (!i18next || !state.resources[state.language]) return;
    if (!i18next.isInitialized) {
      i18next.init({
        resources: state.resources,
        lng: state.language,
        fallbackLng: FALLBACK,
        supportedLngs: state.supportedLanguages.map(function (language) { return language.code; }),
        load: 'currentOnly',
        keySeparator: false,
        nsSeparator: false,
        returnEmptyString: false,
        interpolation: {escapeValue: false},
      });
    }
    var elements = root.querySelectorAll('[data-i18n]');
    for (var i = 0; i < elements.length; i++) {
      elements[i].textContent = i18next.t(elements[i].getAttribute('data-i18n'));
    }
    var attributes = [
      ['data-i18n-title', 'title'],
      ['data-i18n-aria-label', 'aria-label'],
      ['data-i18n-placeholder', 'placeholder'],
    ];
    for (var j = 0; j < attributes.length; j++) {
      var dataAttribute = attributes[j][0];
      var targetAttribute = attributes[j][1];
      var translated = root.querySelectorAll('[' + dataAttribute + ']');
      for (var k = 0; k < translated.length; k++) {
        translated[k].setAttribute(targetAttribute, i18next.t(translated[k].getAttribute(dataAttribute)));
      }
    }
    document.documentElement.classList.remove('i18n-pending');
  }

  state.applyDocument = applyDocument;
  state.ready = loadJson('languages.json').then(function (supported) {
    var codes = supported.map(function (language) { return language.code; });
    var language = chooseLanguage(codes);
    var needed = language === FALLBACK ? [FALLBACK] : [language, FALLBACK];
    return Promise.all(needed.map(function (code) { return loadJson(code + '.json'); })).then(function (translations) {
      var resources = {};
      for (var i = 0; i < needed.length; i++) {
        resources[needed[i]] = {translation: translations[i]};
      }
      state.supportedLanguages = supported;
      state.resources = resources;
      state.language = language;
      root.lang = language;
      return state;
    });
  }).catch(function () {
    return state;
  });
  globalThis.__playrxI18nBoot = state;
})();
