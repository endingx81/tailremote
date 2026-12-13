// Only the video moves. The same cached rectangle maps local input to the remote desktop.
export function createZoom(stage, video) {
  let viewport, frame, baseWidth, baseHeight, savedZoom = null;
  let scale = 1,
    maxScale = 1,
    dpr = 1,
    sourceWidth = 0,
    sourceHeight = 0,
    keyboardInset = 0,
    keyboardMargin = 0,
    autoKbShiftY = 0,
    kbAnchorNormY = null,
    kbUserPanned = false,
    kbPanTimer = null;

  function clearKbPan() {
    if (kbPanTimer) {
      clearTimeout(kbPanTimer);
      kbPanTimer = null;
    }
    video.classList?.remove('kb-pan');
  }

  function startKbPan() {
    clearKbPan();
    video.classList?.add('kb-pan');
    kbPanTimer = setTimeout(() => {
      kbPanTimer = null;
      video.classList?.remove('kb-pan');
    }, 240);
    kbPanTimer?.unref?.();
  }

  function offset(start, viewLength, imageLength) {
    return imageLength <= viewLength
      ? (viewLength - imageLength) / 2
      : Math.max(viewLength - imageLength, Math.min(0, start));
  }

  function offsetY(start, viewLength, imageLength) {
    const slack = keyboardInset > 0 ? keyboardInset + keyboardMargin : 0;
    if (imageLength <= viewLength) {
      const centered = (viewLength - imageLength) / 2;
      return slack > 0
        ? Math.max(centered - slack, Math.min(centered, start))
        : centered;
    }
    return Math.max(viewLength - imageLength - slack, Math.min(0, start));
  }

  let onChange = null;

  function place(requested, u, v, point) {
    scale = Math.max(1, Math.min(maxScale, requested));
    const width = baseWidth * scale;
    const height = baseHeight * scale;
    const x = offset(point.x - viewport.left - u * width, viewport.width, width);
    const y = offsetY(point.y - viewport.top - v * height, viewport.height, height);
    frame = { left: viewport.left + x, top: viewport.top + y, width, height };
    video.style.transform = 'translate3d(' + x + 'px,' + y + 'px,0) scale(' + scale + ')';
    if (scale > 1) {
      const mid = center(viewport);
      const shift = keyboardInset > 0 && !kbUserPanned ? autoKbShiftY : 0;
      savedZoom = {
        pixelRatio: (frame.width / sourceWidth) * dpr,
        u: (mid.x - frame.left) / frame.width,
        v: (mid.y - (frame.top - shift)) / frame.height,
        sourceWidth,
        sourceHeight,
      };
    } else {
      savedZoom = null;
    }
    onChange?.();
  }

  function center(rect) {
    return { x: rect.left + rect.width / 2, y: rect.top + rect.height / 2 };
  }

  function measure() {
    const next = stage.getBoundingClientRect();
    if (!next.width || !next.height || !video.videoWidth || !video.videoHeight) {
      frame = null;
      scale = maxScale = 1;
      onChange?.();
      return;
    }
    let u = 0.5,
      v = 0.5,
      pixelRatio = 0;
    const prevAutoShiftY = keyboardInset > 0 && !kbUserPanned ? autoKbShiftY : 0;
    const prevFrameHeight = frame ? frame.height : 0;
    const prevShiftNorm = prevFrameHeight > 0 ? prevAutoShiftY / prevFrameHeight : 0;
    if (frame) {
      const oldCenter = center(viewport);
      u = (oldCenter.x - frame.left) / frame.width;
      v = (oldCenter.y - (frame.top - prevAutoShiftY)) / frame.height;
      pixelRatio = scale > 1 ? (frame.width / sourceWidth) * dpr : 0;
    } else if (
      savedZoom &&
      savedZoom.sourceWidth === video.videoWidth &&
      savedZoom.sourceHeight === video.videoHeight
    ) {
      ({ u, v, pixelRatio } = savedZoom);
    } else {
      savedZoom = null;
    }
    viewport = next;
    dpr = window.devicePixelRatio;
    sourceWidth = video.videoWidth;
    sourceHeight = video.videoHeight;
    const fit = Math.min(next.width / sourceWidth, next.height / sourceHeight);
    // Allow generous pinch zoom on phones even in landscape or 1x streams.
    maxScale = Math.max(5, 2 / (fit * dpr));
    baseWidth = sourceWidth * fit;
    baseHeight = sourceHeight * fit;
    video.style.width = baseWidth + 'px';
    video.style.height = baseHeight + 'px';
    clearKbPan();
    autoKbShiftY = 0;
    const nextScale = pixelRatio ? pixelRatio / (fit * dpr) : 1;
    if (keyboardInset > 0 && !kbUserPanned && (kbAnchorNormY !== null || prevShiftNorm !== 0)) {
      const savedInset = keyboardInset;
      const savedMargin = keyboardMargin;
      keyboardInset = 0;
      keyboardMargin = 0;
      const clampedScale = Math.max(1, Math.min(maxScale, nextScale));
      const newHeight = baseHeight * clampedScale;
      const mid = center(next);
      const clampedBaseY = offsetY(mid.y - next.top - v * newHeight, next.height, newHeight);
      keyboardInset = savedInset;
      keyboardMargin = savedMargin;
      let desiredShift = prevShiftNorm * newHeight;
      if (kbAnchorNormY !== null) {
        const baseAnchorY = next.top + clampedBaseY + kbAnchorNormY * newHeight;
        const safeBottom = next.top + next.height - keyboardInset - keyboardMargin;
        desiredShift = baseAnchorY > safeBottom ? safeBottom - baseAnchorY : 0;
      }
      const nextY = offsetY(clampedBaseY + desiredShift, next.height, newHeight);
      autoKbShiftY = nextY - clampedBaseY;
      place(nextScale, u, 0, { x: mid.x, y: next.top + nextY });
    } else {
      place(nextScale, u, v, center(next));
    }
  }

  function zoomAt(requested, anchor, target = anchor) {
    if (!frame) return;
    clearKbPan();
    autoKbShiftY = 0;
    kbUserPanned = keyboardInset > 0;
    place(
      requested,
      (anchor.x - frame.left) / frame.width,
      (anchor.y - frame.top) / frame.height,
      target,
    );
  }

  function setKeyboardInset(px, anchorClientY, marginPx) {
    const next = Math.max(0, Number(px) || 0);
    const defaultMargin = Number.isFinite(anchorClientY) ? 36 : 0;
    const margin = Math.max(0, marginPx === undefined ? defaultMargin : Number(marginPx) || 0);
    const prev = keyboardInset;
    const prevMargin = keyboardMargin;
    if (next === prev && (next === 0 || margin === prevMargin) && anchorClientY == null) return;
    keyboardInset = next;
    keyboardMargin = next > 0 ? margin : 0;
    if (!frame || !viewport) return;

    const curY = frame.top - viewport.top;
    let targetTop = frame.top;
    let baseY = curY - autoKbShiftY;
    if (next === 0) {
      if (prev > 0 && autoKbShiftY !== 0 && !kbUserPanned) {
        targetTop = frame.top - autoKbShiftY;
      }
      autoKbShiftY = 0;
      kbAnchorNormY = null;
      kbUserPanned = false;
    } else {
      if (prev === 0) {
        autoKbShiftY = 0;
        kbAnchorNormY = null;
        kbUserPanned = false;
        baseY = curY;
      }
      if (!kbUserPanned && Number.isFinite(anchorClientY)) {
        const baseTop = frame.top - autoKbShiftY;
        const baseAnchorY = anchorClientY - autoKbShiftY;
        kbAnchorNormY = frame.height > 0 ? (baseAnchorY - baseTop) / frame.height : null;
        const safeBottom = viewport.top + viewport.height - next - margin;
        const neededShift = baseAnchorY > safeBottom ? safeBottom - baseAnchorY : 0;
        targetTop = baseTop + neededShift;
      }
    }
    const nextY = offsetY(targetTop - viewport.top, viewport.height, frame.height);
    if (Math.abs(nextY - curY) > 0.5) {
      if (next > 0 && !kbUserPanned) {
        autoKbShiftY = nextY - baseY;
      }
      startKbPan();
      place(scale, 0, 0, { x: frame.left, y: viewport.top + nextY });
    }
  }

  const view = {
    get viewport() {
      return viewport;
    },
    get frame() {
      return frame;
    },
    get scale() {
      return scale;
    },
    get isZoomed() {
      return scale > 1;
    },
    get keyboardInset() {
      return keyboardInset;
    },
    zoomAt,
    setKeyboardInset,
    panBy(dx, dy) {
      if (frame && (scale > 1 || keyboardInset > 0)) {
        clearKbPan();
        autoKbShiftY = 0;
        kbUserPanned = keyboardInset > 0;
        place(scale, 0, 0, { x: frame.left + dx, y: frame.top + dy });
      }
    },
    set onChange(fn) {
      onChange = fn;
    },
  };
  new ResizeObserver(measure).observe(stage);
  video.addEventListener('resize', measure);
  video.addEventListener('emptied', measure);
  window.addEventListener('resize', measure);
  function watchDensity() {
    const query = matchMedia('(resolution: ' + window.devicePixelRatio + 'dppx)');
    query.addEventListener(
      'change',
      () => {
        measure();
        watchDensity();
      },
      { once: true },
    );
  }
  watchDensity();
  measure();
  return view;
}


export function createDesktopView(stage, video, extent, getHostScale) {
  let viewMode = 'fit';
  let viewport, imageWidth = 0, imageHeight = 0;
  stage.classList.add('desktopView');
  extent.hidden = false;

  function measure() {
    const bounds = stage.getBoundingClientRect();
    const width = stage.clientWidth;
    const height = stage.clientHeight;
    viewport = { left: bounds.left, top: bounds.top, width, height };
    const hostScale = typeof getHostScale === 'function' ? Number(getHostScale()) : 0;
    const logicalScale = hostScale > 0 ? 1 / hostScale : 1 / devicePixelRatio;
    const scale = viewMode === 'actual' ? logicalScale :
      Math.min(width / video.videoWidth, height / video.videoHeight);
    imageWidth = video.videoWidth * scale || 0;
    imageHeight = video.videoHeight * scale || 0;
    extent.style.width = imageWidth + 'px';
    extent.style.height = imageHeight + 'px';
    const left = Math.max(0, (width - imageWidth) / 2);
    const top = Math.max(0, (height - imageHeight) / 2);
    video.style.width = imageWidth + 'px';
    video.style.height = imageHeight + 'px';
    video.style.transform = 'translate(' + left + 'px,' + top + 'px)';
  }

  new ResizeObserver(measure).observe(stage);
  video.addEventListener('resize', measure);
  video.addEventListener('emptied', measure);
  window.addEventListener('resize', measure);
  function watchDensity() {
    matchMedia('(resolution: ' + devicePixelRatio + 'dppx)').addEventListener('change', () => {
      measure();
      watchDensity();
    }, { once: true });
  }
  watchDensity();
  measure();
  return {
    get viewport() { return viewport; },
    get frame() {
      if (!imageWidth || !imageHeight) return null;
      return {
        left: viewport.left + Math.max(0, (viewport.width - imageWidth) / 2) - stage.scrollLeft,
        top: viewport.top + Math.max(0, (viewport.height - imageHeight) / 2) - stage.scrollTop,
        width: imageWidth,
        height: imageHeight,
      };
    },
    get viewMode() { return viewMode; },
    setViewMode(next) {
      viewMode = next;
      stage.classList.toggle('actualPixels', next === 'actual');
      stage.scrollTo(0, 0);
      measure();
    },
  };
}
