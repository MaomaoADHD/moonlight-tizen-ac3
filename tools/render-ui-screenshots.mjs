#!/usr/bin/env node
/**
 * Render deterministic screenshots of the real Moonlight Tizen web UI.
 *
 * This tool only injects fixture data into the browser DOM. It does not modify
 * application files, settings, IndexedDB, host records, or streaming state.
 *
 * Requirements (from the repository root):
 *   npm install --no-save playwright
 *   npx playwright install chromium
 *
 * Usage:
 *   node tools/render-ui-screenshots.mjs
 *   node tools/render-ui-screenshots.mjs --scenario hosts
 *   node tools/render-ui-screenshots.mjs --scenario apps --theme original
 *   node tools/render-ui-screenshots.mjs --output /tmp/moonlight-shots
 *
 * Scenarios: all, settings, hosts, stream, apps, audio.
 */
import { chromium } from 'playwright';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { mkdir } from 'node:fs/promises';

const args = process.argv.slice(2);
function option(name, fallback) {
  const index = args.indexOf(name);
  return index >= 0 && args[index + 1] ? args[index + 1] : fallback;
}

const scenario = option('--scenario', 'all').toLowerCase();
const theme = option('--theme', 'original');
const outputDir = resolve(option('--output', 'artifacts/ui-screenshots'));
const indexUrl = pathToFileURL(resolve('wasm/index.html')).href;
const scenarios = ['settings', 'hosts', 'stream', 'apps', 'audio'];
if (scenario !== 'all' && !scenarios.includes(scenario)) {
  throw new Error('Unknown scenario "' + scenario + '". Use: all, ' + scenarios.join(', '));
}
if (!['original', 'black-orange', 'graphite-red', 'forest', 'midnight-violet'].includes(theme)) {
  throw new Error('Unknown theme: ' + theme);
}

const games = [
  ['Cyberpunk 2077', 1091500],
  ['The Witcher 3: Wild Hunt', 292030],
  ['Forza Horizon 5', 1551360],
  ['Red Dead Redemption 2', 1174180],
  ['Baldur’s Gate 3', 1086940],
  ['Elden Ring', 1245620],
  ['Grand Theft Auto V', 271590],
  ['Sekiro: Shadows Die Twice', 814380],
  ['Hogwarts Legacy', 990080],
  ['Resident Evil 4', 2050650],
  ['God of War', 1593500],
  ['Horizon Zero Dawn', 1151640],
  ['Marvel’s Spider-Man Remastered', 1817070],
  ['Starfield', 1716740],
  ['Apex Legends', 1172470],
  ['Destiny 2', 1085660],
  ['Rust', 252490],
  ['Dota 2', 570],
  ['Lethal Company', 1966720],
  ['No Man’s Sky', 275850],
  ['Death Stranding', 1190460],
  ['Control Ultimate Edition', 870780],
  ['DOOM Eternal', 782330],
  ['Hades', 1145360],
  ['Hollow Knight', 367520],
  ['Metro Exodus', 412020],
  ['Assassin’s Creed Valhalla', 2208920],
  ['The Last of Us Part I', 1888930],
  ['Final Fantasy VII Remake', 1462040],
  ['Bioshock Infinite', 8870]
].map(([title, appId]) => ({
  title,
  image: 'https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/' +
    appId + '/library_600x900_2x.jpg'
}));

const gameplayImage =
  'https://cdn.cloudflare.steamstatic.com/steam/apps/1091500/' +
  'ss_0002f18563d313bdd1d82c725d411408ebf762b0.1920x1080.jpg?t=1695308476';

const browser = await chromium.launch({ headless: true });
try {
  for (const name of (scenario === 'all' ? scenarios : [scenario])) {
    // The Apps catalogue needs a little more vertical and horizontal room to
    // show 25 original-size cards without shrinking or restyling the real UI.
    const viewport = name === 'apps'
      ? { width: 3200, height: 1800 }
      : { width: 1920, height: 1080 };
    const page = await browser.newPage({ viewport, deviceScaleFactor: 1 });
    page.setDefaultTimeout(20000);

    // Match the existing catalogue renderer: stub only the Tizen startup API.
    await page.addInitScript(() => {
      window.tizen = {
        application: {
          getCurrentApplication: () => ({ getRequestedAppControl: () => null })
        }
      };
    });

    await page.goto(indexUrl, { waitUntil: 'networkidle' });
    await page.evaluate(({ theme }) => {
      document.body.dataset.colorTheme = theme;
      document.documentElement.classList.remove('app-starting');
      document.documentElement.classList.add('normal-launch-background-ready');
      document.getElementById('html-launch-splash')?.remove();
      document.getElementById('stream-transition-layer')?.remove();
      document.getElementById('settings-transition-overlay')?.remove();

      const mainLayer = document.getElementById('main-ui-layer');
      if (mainLayer) {
        mainLayer.classList.remove('ui-inactive');
        mainLayer.style.opacity = '1';
        mainLayer.style.display = '';
        mainLayer.setAttribute('aria-hidden', 'false');
      }
      const main = document.getElementById('main-content');
      if (main) {
        main.classList.remove('fullscreen');
        main.style.display = '';
        main.style.opacity = '1';
      }
      document.getElementById('background-layer')?.style.setProperty('display', 'none');
      document.getElementById('screensaver-overlay')?.style.setProperty('display', 'none');
      document.getElementById('popup-layer')?.style.setProperty('display', '');
      document.querySelectorAll('#popup-layer .mdl-tooltip').forEach((item) => {
        item.style.display = 'none';
      });
      document.getElementById('wasmSpinner')?.style.setProperty('display', 'none');
      document.getElementById('listener')?.style.setProperty('display', 'none');
      document.querySelectorAll('.ambient-wave-wrapper, .bubbles-background, .symbols-background')
        .forEach((element) => { element.style.display = 'none'; });

      // Keep the repository's own theme variables, typography, MDL controls,
      // spacing, shadows, borders and state styles. Only stop motion for stills.
      const freeze = document.createElement('style');
      freeze.id = 'screenshot-motion-freeze';
      freeze.textContent = `*, *::before, *::after {
        animation: none !important;
        transition: none !important;
        caret-color: transparent !important;
      }`;
      document.head.appendChild(freeze);
    }, { theme });

    if (name === 'settings') {
      await page.evaluate(() => {
        const main = document.getElementById('main-content');
        main.classList.add('settings-view-active');
        document.getElementById('hosts-carousel-viewport').style.display = 'none';
        document.getElementById('host-grid').style.display = 'none';
        document.getElementById('game-grid').style.display = 'none';

        const settings = document.getElementById('settings-list');
        settings.classList.remove('hide-container');
        settings.style.display = 'flex';
        settings.style.visibility = 'visible';

        document.querySelectorAll('.settings-options').forEach((item) => {
          item.style.display = 'none';
        });
        document.querySelectorAll('.settings-category').forEach((item) => {
          item.classList.remove('selected', 'hovered');
        });
        document.querySelector('.settings-category[data-category="interfaceSettings"]')
          ?.classList.add('selected');

        const pane = document.getElementById('interfaceSettings');
        pane.style.display = 'block';
        const rightPane = document.getElementById('settings-right-pane');
        rightPane.classList.remove('settings-pane-dimmed');
        rightPane.scrollTop = 0;

        document.getElementById('header-title').textContent = 'Settings';
        document.getElementById('main-header').style.display = '';
        document.getElementById('main-header').querySelectorAll('.mdl-layout__header-row > *')
          .forEach((item) => { item.style.display = ''; });
        ['settingsBtn', 'refreshHostsBtn', 'supportBtn', 'regenerateAppImagesBtn',
          'gamepadTestBtn', 'localAudioTestBtn'].forEach((id) => {
          const element = document.getElementById(id);
          if (element) element.style.display = 'none';
        });
        document.getElementById('restoreDefaultsBtn').style.display = '';
        document.getElementById('goBackBtn').style.display = '';
      });
    }

    if (name === 'hosts') {
      await page.evaluate(() => {
        document.getElementById('settings-list').style.display = 'none';
        document.getElementById('game-grid').style.display = 'none';
        const viewport = document.getElementById('hosts-carousel-viewport');
        viewport.style.display = 'flex';
        viewport.style.visibility = 'visible';
        const clip = document.getElementById('hosts-carousel-clip');
        clip.style.display = 'flex';
        clip.style.flex = '0 0 auto';
        clip.style.height = '100%';
        const grid = document.getElementById('host-grid');
        grid.replaceChildren();
        grid.classList.remove('host-grid-locked', 'host-grid-overflow-left', 'host-grid-overflow-right');
        grid.style.display = 'flex';
        grid.style.height = '100%';
        grid.style.justifyContent = 'flex-start';
        grid.style.alignItems = 'center';
        grid.style.transform = 'none';

        const hosts = [
          { uid: 'demo-online', name: 'Gaming PC · Living Room', state: 'connected' },
          { uid: 'demo-unpaired', name: 'Workstation · Office', state: 'unpaired' },
          { uid: 'demo-disconnected', name: 'Gaming Laptop', state: 'disconnected' },
          { uid: 'demo-online-2', name: 'Media Server', state: 'connected' }
        ];
        hosts.forEach((host) => {
          const card = document.createElement('div');
          card.id = 'host-container-' + host.uid;
          card.className = 'host-container mdl-card mdl-shadow--4dp';
          card.setAttribute('role', 'link');
          card.setAttribute('tabindex', '0');
          card.setAttribute('aria-label', host.name);

          const cell = document.createElement('div');
          cell.id = 'host-' + host.uid;
          cell.className = 'mdl-card__title mdl-card--expand';
          const title = document.createElement('div');
          title.className = 'host-title mdl-card__title-text';
          const text = document.createElement('span');
          text.className = 'host-text disable-animation';
          text.textContent = host.name;
          title.appendChild(text);
          cell.appendChild(title);
          card.appendChild(cell);

          const menu = document.createElement('div');
          menu.id = 'hostMenuButton-' + host.uid;
          menu.className = 'host-menu';
          menu.setAttribute('aria-hidden', 'true');
          card.appendChild(menu);

          const icon = document.createElement('i');
          icon.id = 'host-status-' + host.uid;
          icon.className = 'material-symbols-outlined host-center-icon';
          if (host.state === 'connected') {
            icon.textContent = 'wifi';
            icon.classList.add('host-center-icon--connected');
          } else if (host.state === 'unpaired') {
            icon.textContent = 'lock';
            icon.classList.add('host-center-icon--unpaired');
          } else {
            icon.textContent = 'warning';
            icon.classList.add('host-center-icon--disconnected');
            card.classList.add('host-container-disconnected');
          }
          card.appendChild(icon);
          grid.appendChild(card);
        });

        // Reproduce updateHostsCarousel() after replacing the real host nodes.
        // The clip and track must have explicit measured widths: a percentage
        // width on the flex track leaves the clip with a zero intrinsic width.
        const cards = Array.from(grid.children);
        const firstCard = cards[0];
        const firstCardStyle = getComputedStyle(firstCard);
        const step = firstCard.offsetWidth +
          (parseFloat(firstCardStyle.marginLeft) || 0) +
          (parseFloat(firstCardStyle.marginRight) || 0);
        const viewportStyle = getComputedStyle(viewport);
        const horizontalPadding =
          (parseFloat(viewportStyle.paddingLeft) || 0) +
          (parseFloat(viewportStyle.paddingRight) || 0);
        const usableWidth = Math.max(0, viewport.clientWidth - horizontalPadding);
        const visibleCount = Math.min(4, Math.max(1, Math.floor(usableWidth / step)));
        const pageWidth = Math.min(cards.length, visibleCount) * step;
        clip.style.width = (pageWidth + 8) + 'px';
        grid.style.width = (cards.length * step) + 'px';
        grid.style.transform = 'translate3d(4px, 0, 0)';
        grid.dataset.carouselStart = '0';

        document.getElementById('header-title').textContent = 'Hosts';
        document.getElementById('main-header').style.display = '';
        ['settingsBtn', 'refreshHostsBtn', 'supportBtn', 'restoreDefaultsBtn'].forEach((id) => {
          document.getElementById(id).style.display = '';
        });
        ['regenerateAppImagesBtn', 'gamepadTestBtn', 'localAudioTestBtn'].forEach((id) => {
          document.getElementById(id).style.display = 'none';
        });
      });
    }

    if (name === 'apps' || name === 'audio') {
      await page.evaluate(({ games, showDialog }) => {
        document.getElementById('hosts-carousel-viewport').style.display = 'none';
        document.getElementById('host-grid').style.display = 'none';
        document.getElementById('settings-list').style.display = 'none';
        const grid = document.getElementById('game-grid');
        grid.replaceChildren();
        grid.style.display = 'flex';
        grid.style.visibility = 'visible';

        const visibleGames = showDialog ? games.slice(0, 15) : games;
        visibleGames.forEach((game, index) => {
          const card = document.createElement('div');
          card.id = 'game-container-' + (index + 1);
          card.className = 'game-container mdl-card mdl-shadow--4dp';
          card.setAttribute('role', 'link');
          card.setAttribute('tabindex', '0');
          card.setAttribute('aria-label', game.title);
          if (index === 0) card.classList.add('current-game-active', 'hovered');

          const cell = document.createElement('div');
          cell.id = 'game-' + (index + 1);
          cell.className = 'mdl-card__title mdl-card--expand';
          const title = document.createElement('div');
          title.className = 'game-title mdl-card__title-text';
          const text = document.createElement('span');
          text.className = 'game-text';
          text.textContent = game.title;
          if (game.title.length <= 20) text.classList.add('disable-animation');
          title.appendChild(text);
          cell.appendChild(title);
          card.appendChild(cell);

          const image = document.createElement('img');
          image.src = game.image;
          image.alt = '';
          image.className = 'fade-in';
          card.appendChild(image);
          grid.appendChild(card);
        });

        document.getElementById('header-title').textContent = 'Apps in Gaming PC · Living Room';
        document.getElementById('main-header').style.display = '';
        ['settingsBtn', 'refreshHostsBtn', 'supportBtn', 'restoreDefaultsBtn'].forEach((id) => {
          document.getElementById(id).style.display = 'none';
        });
        document.getElementById('regenerateAppImagesBtn').hidden = false;
        document.getElementById('regenerateAppImagesBtn').style.display = '';
        document.getElementById('gamepadTestBtn').hidden = false;
        document.getElementById('gamepadTestBtn').style.display = '';
        document.getElementById('localAudioTestBtn').hidden = false;
        document.getElementById('localAudioTestBtn').style.display = '';

        if (showDialog) {
          const overlay = document.getElementById('localAudioTestOverlay');
          const dialog = document.getElementById('localAudioTestDialog');
          overlay.style.display = 'flex';
          overlay.style.visibility = 'visible';
          const warning = document.getElementById('localAudioTestAudioWarning');
          warning.hidden = true;
          const info = document.getElementById('localAudioTestInfoPanel');
          info.hidden = true;
          const video = document.getElementById('localAudioTestVideo');
          video.pause();
          // The repository poster is the real local test media preview.
          if (typeof window.fadeInUiElement === 'function' && window.jQuery) {
            window.fadeInUiElement(window.jQuery(overlay), 'flex');
          }
          if (typeof window.showUiDialog === 'function') {
            window.showUiDialog(dialog);
          } else if (!dialog.open) {
            dialog.showModal();
          }
          document.getElementById('localAudioTestStop').disabled = true;
        }
      }, { games, showDialog: name === 'audio' });
    }

    if (name === 'stream') {
      await page.evaluate(({ gameplayImage }) => {
        document.getElementById('main-ui-layer').style.display = 'none';
        document.getElementById('stream-transition-layer')?.remove();
        const background = document.createElement('div');
        background.id = 'screenshot-gameplay-background';
        background.style.cssText =
          'position:fixed;inset:0;z-index:20;background:#080b12 url("' +
          gameplayImage + '") center center / cover no-repeat;';
        document.body.appendChild(background);

        const layer = document.getElementById('stream-diagnostics-layer');
        layer.style.display = 'block';
        layer.style.visibility = 'visible';
        layer.style.position = 'fixed';
        layer.style.inset = '0';
        layer.style.zIndex = '30';
        layer.style.pointerEvents = 'none';
        const stats = document.getElementById('performance-stats');
        stats.replaceChildren();
        stats.style.display = 'block';
        // Let the application's own #performance-stats rules determine the
        // overlay position, typography, spacing and transparent background.

        const pills = document.createElement('div');
        pills.className = 'performance-stats-pills';
        [
          ['HEVC', true], ['HDR', true], ['E-AC-3', true], ['5.1', true],
          ['HW DEC', true], ['FEC', false]
        ].forEach(([label, active]) => {
          const pill = document.createElement('span');
          pill.className = 'performance-stats-pill' + (active ? ' is-active' : '');
          pill.textContent = label;
          pills.appendChild(pill);
        });
        stats.appendChild(pills);

        const text = document.createElement('div');
        text.className = 'performance-stats-text';
        const rows = [
          ['Streaming engine:', 'ESPlusPlayer'],
          ['Resolution:', '2560 × 1440 (1440p) @ 60 FPS'],
          ['Video stream:', 'HEVC (Main10), HDR10'],
          ['Audio stream:', 'E-AC-3 (5.1, 6 channels, 768 kbps) [Hardware]'],
          ['Network:', 'Ethernet · 1 Gbps'],
          ['Bitrate:', '48.0 Mbps'],
          ['Incoming frame rate:', '60 FPS'],
          ['Average network latency:', '4.8 ms'],
          ['Average decoding time:', '2.1 ms'],
          ['Frames dropped by network:', '0 (0.00%)'],
          ['Frames dropped by decoder:', '0 (0.00%)']
        ];
        rows.forEach(([label, value]) => {
          const row = document.createElement('div');
          row.className = 'performance-stats-row';
          const labelNode = document.createElement('span');
          labelNode.className = 'performance-stats-label';
          labelNode.textContent = label + ' ';
          const valueNode = document.createElement('span');
          valueNode.className = 'performance-stats-value';
          valueNode.textContent = value;
          row.append(labelNode, valueNode);
          text.appendChild(row);
        });
        stats.appendChild(text);

        const graph = document.createElement('canvas');
        graph.id = 'performance-stats-graph';
        graph.width = 560;
        graph.height = 116;
        graph.style.cssText = 'display:block;width:100%;height:116px;margin-top:16px;';
        stats.appendChild(graph);
        const ctx = graph.getContext('2d');
        if (ctx) {
          ctx.fillStyle = 'rgba(255,255,255,.05)';
          ctx.fillRect(0, 0, graph.width, graph.height);
          ctx.strokeStyle = 'rgba(255,255,255,.14)';
          ctx.lineWidth = 1;
          for (let y = 20; y < graph.height; y += 24) {
            ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(graph.width, y); ctx.stroke();
          }
          ctx.strokeStyle = '#35c879';
          ctx.lineWidth = 2;
          ctx.beginPath();
          for (let x = 0; x < graph.width; x += 8) {
            const y = 48 + Math.sin(x / 28) * 7 + Math.sin(x / 9) * 2 +
              (x > 310 && x < 340 ? 8 : 0);
            if (x === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
          }
          ctx.stroke();
        }
      }, { gameplayImage });
    }

    // Wait for fonts, then decode every cover/poster and background image.
    await page.evaluate(() => document.fonts.ready);
    const imageStatus = await page.evaluate(async () => {
      const images = Array.from(document.images);
      return Promise.all(images.map(async (image) => {
        try {
          await image.decode();
          return { src: image.currentSrc || image.src, loaded: image.naturalWidth > 0 };
        } catch {
          return { src: image.currentSrc || image.src, loaded: false };
        }
      }));
    });
    const failed = imageStatus.filter((item) => !item.loaded);
    if (failed.length) {
      console.warn('[' + name + '] ' + failed.length + ' image(s) did not load:');
      failed.forEach((item) => console.warn('  ' + item.src));
    }
    if (name === 'stream') {
      const gameplayLoaded = await page.evaluate(async (url) => {
        const image = new Image();
        image.src = url;
        try { await image.decode(); return image.naturalWidth >= 1920; }
        catch { return false; }
      }, gameplayImage);
      if (!gameplayLoaded) throw new Error('Could not decode the gameplay background image: ' + gameplayImage);
      await page.waitForFunction(() => {
        const el = document.getElementById('screenshot-gameplay-background');
        return !!el && getComputedStyle(el).backgroundImage !== 'none';
      });
    }

    const validation = await page.evaluate((name) => {
      const visible = (element) => {
        if (!element) return false;
        const rect = element.getBoundingClientRect();
        const style = getComputedStyle(element);
        return style.display !== 'none' && style.visibility !== 'hidden' &&
          rect.width > 0 && rect.height > 0;
      };
      if (name === 'settings') {
        return { ok: visible(document.getElementById('interfaceSettings')) &&
          visible(document.getElementById('settings-right-pane')), detail: 'interface settings pane visible' };
      }
      if (name === 'hosts') {
        const cards = Array.from(document.querySelectorAll('#host-grid > .host-container'));
        const clip = document.getElementById('hosts-carousel-clip');
        const dimensionsValid = !!clip && clip.getBoundingClientRect().width > 0 &&
          cards.length === 4 && cards.every((card) => {
            const rect = card.getBoundingClientRect();
            return rect.width >= 280 && rect.height >= 230 &&
              rect.left >= 0 && rect.right <= innerWidth;
          });
        const statuses = ['host-center-icon--connected', 'host-center-icon--unpaired',
          'host-center-icon--disconnected'];
        const statesValid = statuses.every((cls) =>
          cards.some((card) => card.querySelector('.' + cls)));
        return { ok: dimensionsValid && statesValid,
          detail: cards.length + ' host cards; carousel clip and card dimensions ' +
            (dimensionsValid ? 'valid' : 'invalid') + '; requested states ' +
            (statesValid ? 'present' : 'missing') };
      }
      if (name === 'apps') {
        const cards = Array.from(document.querySelectorAll('#game-grid > .game-container'));
        const visibleCards = cards.filter((card) => {
          const rect = card.getBoundingClientRect();
          return rect.width > 0 && rect.height > 0 && rect.top >= 0 &&
            rect.left >= 0 && rect.bottom <= innerHeight && rect.right <= innerWidth;
        });
        const active = cards.some((card) => card.classList.contains('current-game-active') &&
          card.classList.contains('hovered'));
        return { ok: cards.length >= 25 && visibleCards.length >= 25 && active,
          detail: cards.length + ' cards, ' + visibleCards.length + ' fully visible; selected/running marker ' + (active ? 'present' : 'missing') };
      }
      if (name === 'audio') {
        const dialog = document.getElementById('localAudioTestDialog');
        return { ok: !!dialog && dialog.open && visible(dialog), detail: 'local sound test dialog open' };
      }
      const background = document.getElementById('screenshot-gameplay-background');
      const stats = document.getElementById('performance-stats');
      return { ok: visible(background) && visible(stats) &&
        stats.querySelectorAll('.performance-stats-row').length >= 8,
        detail: 'gameplay background and populated statistics overlay visible' };
    }, name);
    if (!validation.ok) {
      throw new Error('Screenshot scenario "' + name + '" did not meet its visual checks: ' + validation.detail);
    }
    console.log('Validated ' + name + ': ' + validation.detail);

    await mkdir(outputDir, { recursive: true });
    const output = resolve(outputDir, 'moonlight-' + name + '.png');
    await page.screenshot({ path: output, type: 'png', fullPage: false });
    console.log('Rendered ' + output + ' (' + viewport.width + 'x' + viewport.height + ')');
    if (name === 'apps') {
      const count = await page.locator('#game-grid > .game-container').count();
      if (count < 25) throw new Error('Apps screenshot fixture has only ' + count + ' cards.');
      console.log('Apps fixture: ' + count + ' cards; first card is selected and marked as running.');
    }
    await page.close();
  }
} finally {
  await browser.close();
}
