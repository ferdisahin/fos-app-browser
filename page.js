/*
 * Runs in every frame of every page, in a world of its own: the page sees neither these functions nor their
 * variables. It moves the focus with the arrow keys, finds the film of a page, shows it over the whole screen
 * and controls it. Frames talk to each other with messages, because a film is often in a frame of another site.
 * A page could send such messages as well. All it could reach that way is its own film.
 */
var fos = (() => {
    'use strict';
    const top = window === window.top, mark = 'fos-tv-screen';
    const tell = (word, value) => window.webkit.messageHandlers.fos.postMessage(word + (value === undefined ? '' : ' ' + value));
    const down = (message) => { for (let i = 0; i < window.frames.length; ++i) window.frames[i].postMessage({ [mark]: message }, '*'); };
    const up = (message) => { if (!top) window.parent.postMessage({ [mark]: message }, '*'); };

    /* Many players sit in a shadow tree, a part of the page that ordinary searches pass over. */
    const roots = new Set([document]);
    const events = [];
    const listen = (name, handler) => {
        events.push([name, handler]);
        for (const root of roots) root.addEventListener(name, handler, true);
    };
    const explore = () => {
        for (const root of roots) if (root !== document && !root.host.isConnected) roots.delete(root);
        for (const root of roots) for (const element of root.querySelectorAll('*')) {
            const inner = element.shadowRoot;
            if (!inner || roots.has(inner)) continue;
            roots.add(inner); /* Is visited by the outer loop as well. */
            for (const [name, handler] of events) inner.addEventListener(name, handler, true);
            const sheet = new CSSStyleSheet();
            sheet.replaceSync(fosStyle);
            inner.adoptedStyleSheets = [...inner.adoptedStyleSheets, sheet];
        }
    };
    const all = (selector) => [...roots].flatMap((root) => [...root.querySelectorAll(selector)]);
    const at = (x, y) => {
        let element = document.elementFromPoint(x, y);
        while (element && element.shadowRoot) {
            const inner = element.shadowRoot.elementFromPoint(x, y);
            if (!inner || inner === element || !element.shadowRoot.contains(inner)) break;
            element = inner;
        }
        return element;
    };
    const parentOf = (node) => node.assignedSlot || node.parentElement || (node.getRootNode() instanceof ShadowRoot ? node.getRootNode().host : null);
    const holds = (outer, node) => {
        while (node && node !== outer) node = parentOf(node);
        return Boolean(node);
    };
    for (const wait of [1000, 3000, 8000]) setTimeout(explore, wait);
    document.addEventListener('DOMContentLoaded', explore);
    window.addEventListener('load', explore);

    /*
     * One endless animation anywhere in a page, even far below the screen, has the whole screen drawn again sixty times
     * a second. Those that nobody can see stand still until they come near.
     */
    const resting = new Set();
    const rest = () => {
        const near = (animation) => {
            const target = animation.effect && animation.effect.target;
            if (!target || !target.isConnected) return false;
            const rect = target.getBoundingClientRect();
            return rect.width > 0 && rect.bottom > -200 && rect.top < innerHeight + 200 && rect.right > -200 && rect.left < innerWidth + 200;
        };
        for (const animation of resting) {
            if (animation.playState !== 'paused') resting.delete(animation);
            else if (near(animation)) {
                resting.delete(animation);
                animation.play();
            }
        }
        for (const root of roots) for (const animation of root.getAnimations()) {
            if (animation.playState !== 'running' || !animation.effect || animation.effect.getTiming().iterations !== Infinity || near(animation)) continue;
            animation.pause();
            resting.add(animation);
        }
    };
    setInterval(rest, 1500);
    let rest_soon = 0;
    document.addEventListener('scroll', () => {
        if (!resting.size || rest_soon) return;
        rest_soon = setTimeout(() => { rest_soon = 0; rest(); }, 120);
    }, { capture: true, passive: true });

    const frameOf = (source) => all('iframe, frame, object, embed').find((frame) => frame.contentWindow === source);

    /* Moving from link to link */

    const usual = 'a[href], button, input:not([type=hidden]), select, textarea, summary, video, iframe, [onclick], [contenteditable=""], [contenteditable=true],' +
        '[role=button], [role=link], [role=tab], [role=menuitem], [role=option], [role=checkbox], [role=switch], [tabindex]:not([tabindex="-1"])';
    let current = null, away = 0;

    const visible = (rect) => rect.width >= 6 && rect.height >= 6 && rect.right > 4 && rect.bottom > 4 && rect.left < innerWidth - 4 && rect.top < innerHeight - 4;
    const inside = (rect) => {
        const left = Math.max(rect.left, 0), upper = Math.max(rect.top, 0), right = Math.min(rect.right, innerWidth), lower = Math.min(rect.bottom, innerHeight);
        return { left, top: upper, right, bottom: lower, x: (left + right) / 2, y: (upper + lower) / 2 };
    };
    const large = (rect) => rect.width * rect.height > innerWidth * innerHeight * 0.92;
    /* Parts that only show by the shape of the pointer that they react to a click. Looking for them takes a while, so the answer is kept for a moment. */
    let pointed = [], pointed_at = -Infinity;
    const pointers = () => {
        const start = performance.now();
        if (start - pointed_at < 1500) return pointed;
        pointed = [];
        for (const element of all('div, span, li, img, svg, label, td, p, h1, h2, h3, h4, [style*=cursor]')) {
            const rect = element.getBoundingClientRect();
            if (!visible(rect) || getComputedStyle(element).cursor !== 'pointer') continue;
            const outer = parentOf(element);
            /* The outermost part stands for all in it, and a link or a button for what it holds. */
            if (!(outer && getComputedStyle(outer).cursor === 'pointer') && !element.closest(usual)) pointed.push(element);
            if (performance.now() - start > 60) break; /* A page of many thousand parts must not hold up the key. */
        }
        pointed_at = performance.now();
        return pointed;
    };
    /* What the focus can go to. Whether something lies over it is asked later, and only for the few that are near: that is slow. */
    const targets = () => [...new Set([...all(usual), ...pointers()])].filter((element) => !element.disabled)
        .map((element) => ({ element, rect: element.getBoundingClientRect() }))
        .filter((item) => visible(item.rect) && (!top || !large(item.rect)))
        .map((item) => ({ element: item.element, place: inside(item.rect) }));
    const reachable = ({ element, place }) => {
        for (const [x, y] of [[0.5, 0.5], [0.15, 0.5], [0.5, 0.85]]) {
            const hit = at(place.left + (place.right - place.left) * x, place.top + (place.bottom - place.top) * y);
            if (hit && (holds(element, hit) || holds(hit, element))) return true;
        }
        return false;
    };
    /* The frame around the focus is an element in the top layer, because pages cut off or cover what is drawn around a part of them. */
    let halo = null;
    const settle = () => {
        if (!current || !halo) return;
        const rect = current.getBoundingClientRect(), room = 5;
        const left = Math.max(rect.left - 2, room), upper = Math.max(rect.top - 2, room);
        const right = Math.min(rect.right + 2, innerWidth - room), lower = Math.min(rect.bottom + 2, innerHeight - room);
        const seen = current.isConnected && right - left > 4 && lower - upper > 4;
        for (const [name, value] of [['left', left], ['top', upper], ['width', Math.max(right - left, 0)], ['height', Math.max(lower - upper, 0)]]) halo.style.setProperty(name, `${value}px`);
        halo.style.setProperty('opacity', seen ? '1' : '0');
        halo.style.setProperty('border-radius', getComputedStyle(current).borderRadius);
    };
    const ring = (element) => {
        current = element;
        if (halo) halo.remove();
        if (!element || !document.body) return;
        if (!halo) {
            halo = document.createElement('div');
            halo.setAttribute('popover', 'manual');
            halo.setAttribute('data-fos-ring', '');
            halo.setAttribute('aria-hidden', 'true');
        }
        document.body.append(halo);
        halo.showPopover();
        settle();
        /* Pages move a little after they were touched. */
        for (const wait of [60, 160, 320, 640]) setTimeout(settle, wait);
    };
    window.addEventListener('resize', settle);
    /* The frame is hidden while the page moves: to place it again for every picture costs a third of the speed. */
    let moving = 0;
    document.addEventListener('scroll', () => {
        if (!halo || !current) return;
        if (moving) clearTimeout(moving);
        else halo.style.setProperty('display', 'none', 'important');
        moving = setTimeout(() => {
            moving = 0;
            halo.style.removeProperty('display');
            settle();
        }, 90);
    }, { capture: true, passive: true });
    const scroller = (x, y, vertical, amount) => {
        for (let node = at(x, y); node && node !== document.documentElement && node !== document.body; node = parentOf(node)) {
            const style = getComputedStyle(node), flow = vertical ? style.overflowY : style.overflowX;
            const size = vertical ? node.scrollHeight - node.clientHeight : node.scrollWidth - node.clientWidth, done = vertical ? node.scrollTop : node.scrollLeft;
            if (/auto|scroll/.test(flow) && size > 8 && (amount < 0 ? done > 2 : done < size - 2)) return node;
        }
        const page = document.scrollingElement || document.documentElement;
        const size = vertical ? page.scrollHeight - innerHeight : page.scrollWidth - innerWidth, done = vertical ? page.scrollTop : page.scrollLeft;
        return size > 8 && (amount < 0 ? done > 2 : done < size - 2) ? page : null;
    };

    /* x and y: where the focus is, in this frame. left and upper: where this frame is on the screen. */
    const jump = (direction, x, y, left, upper, skip) => {
        const vertical = direction === 'up' || direction === 'down', forward = direction === 'right' || direction === 'down';
        explore();
        const under = at(Math.min(Math.max(x, 1), innerWidth - 2), Math.min(Math.max(y, 1), innerHeight - 2));
        if (under && under.matches('iframe') && under !== skip) {
            const rect = under.getBoundingClientRect();
            if (rect.width > 60 && rect.height > 40) {
                ring(null);
                under.contentWindow.postMessage({ [mark]: { jump: direction, x: x - rect.left, y: y - rect.top, left: left + rect.left, upper: upper + rect.top } }, '*');
                return;
            }
        }
        /* On a page with a large film the first key goes to the film. */
        if (top && !current && !skip) {
            const film = all('video, [class*=video-player], [class*=player][id*=player]').map((element) => ({ element, rect: element.getBoundingClientRect() }))
                .find(({ element, rect }) => {
                    if (!visible(rect) || large(rect)) return false;
                    const place = inside(rect), seen = (place.right - place.left) * (place.bottom - place.top);
                    return seen > innerWidth * innerHeight * 0.15 && seen > rect.width * rect.height * 0.7 && reachable({ element, place });
                });
            if (film) {
                const place = inside(film.rect);
                ring(film.element);
                tell('target', `${Math.round(place.x)} ${Math.round(place.y)}`);
                return;
            }
        }
        const own = current && current.isConnected ? current.getBoundingClientRect() : null;
        const held = own && visible(own) && x >= own.left - 2 && x <= own.right + 2 && y >= own.top - 2 && y <= own.bottom + 2;
        const from = skip ? inside(skip.getBoundingClientRect()) : held ? inside(own) : { left: x, right: x, top: y, bottom: y, x, y };
        const found = [];
        for (const { element, place } of targets()) {
            if (element === skip || (held && (element === current || holds(element, current)))) continue;
            const ahead = direction === 'right' ? place.left - from.right : direction === 'left' ? from.left - place.right : direction === 'down' ? place.top - from.bottom : from.top - place.bottom;
            const middle = direction === 'right' ? place.x - from.x : direction === 'left' ? from.x - place.x : direction === 'down' ? place.y - from.y : from.y - place.y;
            if (ahead < -6 && !(middle > 8 && ahead > -Math.min(vertical ? place.bottom - place.top : place.right - place.left, 60) * 0.6)) continue;
            if (middle <= 1) continue;
            const gap = vertical ? Math.max(place.left - from.right, from.left - place.right, 0) : Math.max(place.top - from.bottom, from.top - place.bottom, 0);
            const side = vertical ? Math.abs(place.x - from.x) : Math.abs(place.y - from.y);
            if (!vertical && gap > 90) continue;
            const value = Math.max(ahead, 0) + gap * 2.5 + side * 0.25;
            found.push({ element, place, ahead, value });
        }
        found.sort((a, b) => a.value - b.value);
        const best = found.slice(0, 24).find(reachable);
        const amount = (vertical ? innerHeight : innerWidth) * 0.55 * (forward ? 1 : -1);
        const roller = scroller(x, y, vertical, amount);
        /* A far target is reached by scrolling first, so that nothing between is passed over. */
        if (best && !(vertical && roller && best.ahead > innerHeight * 0.6)) {
            ring(best.element);
            tell('target', `${Math.round(left + best.place.x)} ${Math.round(upper + best.place.y)}`);
            const margin = 70, rect = best.element.getBoundingClientRect();
            if (rect.height < innerHeight * 0.7 && !best.element.matches('iframe') && (rect.top < margin || rect.bottom > innerHeight - margin)) {
                const shift = rect.top < margin ? rect.top - margin - 40 : rect.bottom - innerHeight + margin + 40, page = scroller(best.place.x, best.place.y, true, shift);
                if (page) {
                    const before = page.scrollTop;
                    page.scrollBy({ top: shift, behavior: 'instant' });
                    const moved = page.scrollTop - before;
                    tell('target', `${Math.round(left + best.place.x)} ${Math.round(upper + best.place.y - moved)}`);
                }
            }
            return;
        }
        if (roller) {
            roller.scrollBy(vertical ? { top: amount, behavior: 'smooth' } : { left: amount, behavior: 'smooth' });
            tell('scroll', direction);
            return;
        }
        if (top) tell('edge', direction);
        else {
            ring(null);
            up({ left: direction, x, y });
        }
    };

    /* The film of the page */

    let video = null, full = false, told = '', told_at = 0;
    const films = () => all('video');
    const weight = (film) => {
        const rect = film.getBoundingClientRect(), area = rect.width * rect.height;
        return area < 20000 && !full ? 0 : area * (film.paused || film.ended ? 1 : 4) * (film.muted ? 1 : 2);
    };
    const pick = () => {
        if (full && video && video.isConnected) return video;
        const best = films().map((film) => [weight(film), film]).sort((a, b) => b[0] - a[0])[0];
        return best && best[0] > 0 && best[1].readyState > 0 ? best[1] : null;
    };
    const report = (now) => {
        video = pick();
        const time = performance.now();
        let text = 'none';
        if (video) {
            const live = !isFinite(video.duration), end = live ? 0 : video.duration;
            const state = video.error ? 'failed' : video.ended ? 'ended' : video.paused ? 'paused' : video.readyState < 3 || video.seeking ? 'waiting' : 'playing';
            text = `${state} ${video.currentTime.toFixed(1)} ${end.toFixed(1)} ${full ? 1 : 0} ${video.videoWidth} ${video.videoHeight} ${video.muted ? 1 : 0}`;
        }
        if (text === told || (!now && time - told_at < 400)) return;
        if (text === 'none' && told === '') return;
        told = text;
        told_at = time;
        tell('film', text);
    };
    for (const name of ['play', 'playing', 'pause', 'ended', 'seeking', 'seeked', 'waiting', 'loadedmetadata', 'volumechange', 'error', 'emptied'])
        listen(name, (event) => { if (event.target instanceof HTMLVideoElement) report(true); });
    listen('timeupdate', (event) => { if (event.target instanceof HTMLVideoElement) report(false); });
    document.addEventListener('click', () => { for (const wait of [300, 1500, 4000]) setTimeout(explore, wait); }, true);

    /*
     * The film, or the frame that it is in, goes to the top layer of the page: above everything else, whatever the
     * page has done with sizes and layers. That needs no permission of the frame, unlike the full screen of the page.
     */
    const lift = (element, on) => {
        if (on) {
            if (!element.hasAttribute('popover')) {
                element.setAttribute('popover', 'manual');
                element.setAttribute('data-fos-popover', '');
            }
            element.setAttribute('data-fos-full', '');
            /* FOS shows its own. */
            if (element.controls) {
                element.controls = false;
                element.setAttribute('data-fos-controls', '');
            }
            if (!element.matches(':popover-open')) element.showPopover();
        } else {
            if (element.matches(':popover-open')) element.hidePopover();
            element.removeAttribute('data-fos-full');
            if (element.hasAttribute('data-fos-popover')) element.removeAttribute('popover');
            element.removeAttribute('data-fos-popover');
            if (element.hasAttribute('data-fos-controls')) element.controls = true;
            element.removeAttribute('data-fos-controls');
        }
    };
    let lifted = null;
    const show = (element, on) => {
        try {
            if (lifted && (lifted !== element || !on)) lift(lifted, false);
            lifted = on ? element : null;
            document.documentElement.toggleAttribute('data-fos-covered', Boolean(on));
            if (on) lift(element, true);
        } catch (error) { lifted = null; }
        up({ full: on });
    };
    /*
     * Watch how many of its pictures a film in full screen really shows. When too many are left out, FOS gets smaller pictures.
     * The first seconds do not count: many pages are still busy with themselves then.
     */
    let watched = null, slowed = null;
    const measure = (film) => {
        /* A film of this size loses nothing in the smaller pictures. */
        if (full && film === video && film.videoHeight) tell(film === slowed || film.videoHeight <= 720 ? 'heavy' : 'light');
    };
    const watch = (film) => {
        measure(film);
        if (watched === film || !film.requestVideoFrameCallback) return;
        watched = film;
        let last = -1, step = 1, span = 0, shown = 0, slow = 0, rounds = 0;
        const each = (now, { mediaTime }) => {
            if (!full || video !== film || watched !== film) {
                if (watched === film) watched = null;
                return;
            }
            const passed = mediaTime - last;
            last = mediaTime;
            if (passed > 0.005 && passed < 0.5) {
                step = Math.min(step, passed);
                span += passed;
                ++shown;
            }
            if (span >= 3) {
                slow = shown / span < 0.8 / step ? slow + 1 : 0;
                span = shown = 0;
                if (slow === 2) {
                    slowed = film;
                    return measure(film);
                }
                if (++rounds === 20) return;
            }
            film.requestVideoFrameCallback(each);
        };
        setTimeout(() => film.requestVideoFrameCallback(each), 10000);
    };
    listen('resize', (event) => { if (event.target instanceof HTMLVideoElement) measure(event.target); });
    const act = (word, value) => {
        const film = pick();
        if (!film) return down({ act: word, value });
        video = film;
        if (word === 'full') {
            full = Boolean(value);
            if (full) ring(null);
            show(film, full);
            if (full) watch(film);
        } else if (word === 'toggle') film.paused || film.ended ? film.play().catch(() => tell('refused')) : film.pause();
        else if (word === 'play') film.play().catch(() => tell('refused'));
        else if (word === 'pause') film.pause();
        else if (word === 'seek' || word === 'to') {
            const range = film.seekable, first = range.length ? range.start(0) : 0, last = range.length ? range.end(range.length - 1) : film.duration || 0;
            film.currentTime = Math.min(Math.max(word === 'to' ? value : film.currentTime + value, first), Math.max(last - 1, first));
        } else if (word === 'sound') film.muted = false;
        report(true);
    };

    /* Fields. The keyboard of FOS opens when the viewer presses OK on one. */

    let field = null;
    const editable = (node) => node instanceof Element && node.closest('textarea, [contenteditable=""], [contenteditable=true], input:not([type=button], [type=submit], [type=reset],' +
        '[type=checkbox], [type=radio], [type=range], [type=color], [type=file], [type=image], [type=hidden])');
    document.addEventListener('click', (event) => {
        const found = event.isTrusted && editable(event.composedPath()[0]);
        if (!found || found.disabled || found.readOnly) return;
        field = found;
        const secret = found.type === 'password', value = secret ? '' : (found.value ?? found.textContent ?? '');
        const name = found.placeholder || found.getAttribute('aria-label') || (found.labels && found.labels[0] && found.labels[0].textContent) || '';
        tell('field', JSON.stringify({ secret, value: value.slice(0, 400), name: name.trim().slice(0, 80), kind: found.type || 'text', send: sends(found) }));
    }, true);
    /* A field that stands alone, such as one for a search, is sent with the last key. */
    const sends = (node) => node instanceof HTMLInputElement && node.type !== 'password' &&
        (node.type === 'search' || node.name === 'q' || !node.form || [...node.form.elements].filter((other) => editable(other) === other).length === 1);
    const type = (text, send) => {
        if (!field || !field.isConnected) return down({ type: text, send });
        field.focus();
        if (field instanceof HTMLInputElement || field instanceof HTMLTextAreaElement) {
            const own = field instanceof HTMLInputElement ? HTMLInputElement : HTMLTextAreaElement;
            Object.getOwnPropertyDescriptor(own.prototype, 'value').set.call(field, text);
        } else field.textContent = text;
        field.dispatchEvent(new InputEvent('input', { bubbles: true, composed: true, inputType: 'insertText', data: text }));
        field.dispatchEvent(new Event('change', { bubbles: true }));
        /* The key itself comes from the browser, as from a keyboard. */
        if (send) tell('enter');
    };

    window.addEventListener('message', (event) => {
        const message = event.data && typeof event.data === 'object' && event.data[mark];
        if (!message || typeof message !== 'object') return;
        event.stopImmediatePropagation();
        const parent = event.source === window.parent && !top, child = parent ? null : frameOf(event.source);
        if (!parent && !child) return;
        if (parent && typeof message.jump === 'string') jump(message.jump, +message.x || 0, +message.y || 0, +message.left || 0, +message.upper || 0, null);
        else if (parent && typeof message.act === 'string') act(message.act, +message.value || 0);
        else if (parent && typeof message.type === 'string') type(message.type, Boolean(message.send));
        else if (child && 'full' in message) {
            full = Boolean(message.full);
            show(child, full);
        } else if (child && typeof message.left === 'string') {
            const rect = child.getBoundingClientRect();
            jump(message.left, rect.left + (+message.x || 0), rect.top + (+message.y || 0), away.left || 0, away.upper || 0, child);
        }
    }, true);

    return {
        jump: (direction, x, y) => {
            away = { left: 0, upper: 0 };
            jump(direction, x, y, 0, 0, null);
        },
        act, type,
        plain: () => ring(null),
    };
})();
