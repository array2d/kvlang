const floor = 283.3203
const hipHeight = floor - 156.9638
const shoulderHeight = floor - 30.6074
const left = 85.248
const right = 426.752
const span = right - left
const lightAcross = (256 - left) / hipHeight
const lightDepth = (481.3926 - floor) / hipHeight

function point(horizontal, height, width, depth = 0) {
  return { horizontal, height, width, depth }
}

export function walk(phase) {
  const angle = phase * Math.PI * 2
  const passing = (1 - Math.cos(angle)) / 2
  const swing = phase - Math.sin(angle) * 0.2
  const rise = 10 * passing - 7 * Math.sin(angle)
  const hip = point(left + 19 * passing, hipHeight + rise, 73.95)
  const shoulder = point(hip.horizontal + 22 * passing, shoulderHeight + rise, 73.95)
  const hand = point(right - 63 * passing, shoulderHeight - 47 * passing, 60.9)
  const planted = point(right - span * phase, 0, 60.9 + 13.05 * phase)
  const lifted = point(left + span * swing, 30 * passing, 73.95 - 13.05 * swing)
  const knee = point((hip.horizontal + lifted.horizontal) / 2 + 57 * passing,
    (hip.height + lifted.height) / 2 + 5 * passing, (hip.width + lifted.width) / 2)
  return { hip, shoulder, hand, legs: [[planted], [knee, lifted]] }
}

export function dance(phase) {
  const angle = phase * Math.PI * 2
  const sway = Math.sin(angle)
  const beat = Math.sin(2 * angle) ** 2
  const shuffle = Math.max(sway, 0) ** 2
  const kick = Math.max(-sway, 0) ** 2
  const rise = 12 * sway ** 2 - 36 * beat
  const hip = point(left + 99 * shuffle + 31 * beat, hipHeight + rise, 73.95)
  const shoulder = point(left + 113 * kick + 40 * beat - 24 * shuffle, shoulderHeight + rise, 73.95)
  const hand = point(right - 89 * shuffle - 45 * beat, shoulderHeight + 13 * kick - 73 * shuffle - 28 * beat, 60.9)
  const heel = point(left + 27 * shuffle, 45 * shuffle, 73.95, 11 * shuffle)
  const toe = point(right - 90 * kick - 54 * beat, 69 * kick, 60.9, -14 * kick)
  const knee = point((hip.horizontal + heel.horizontal) / 2 + 82 * shuffle + 30 * beat,
    (hip.height + heel.height) / 2, 73.95)
  return { hip, shoulder, hand, legs: [[knee, heel], [toe]] }
}

function shadow({ horizontal, height, width, depth }) {
  return point(horizontal + lightAcross * height, 0, width, depth + lightDepth * height)
}

function terminal({ horizontal, height, width, depth }) {
  return [horizontal - width / 2, floor + depth - height, horizontal + width / 2]
}

function stroke(start, end) {
  const [startLeft, startLevel, startRight] = terminal(start)
  const [endLeft, endLevel, endRight] = terminal(end)
  return `M${startLeft} ${startLevel}H${startRight}L${endRight} ${endLevel}H${endLeft}Z`
}

export function projectPose({ hip, shoulder, hand, legs }) {
  let person = stroke(shoulder, hip) + stroke(hand, hip)
  let projection = ''
  for (const leg of legs) {
    let joint = hip
    for (const next of leg) {
      person += stroke(joint, next)
      projection += stroke(shadow(next), shadow(joint))
      joint = next
    }
  }
  return [person, projection]
}

export function animateLogo(image, mark) {
  const wordmark = image.parentElement
  const logo = new DOMParser().parseFromString(mark, "image/svg+xml").documentElement
  const [body, shadow] = logo.querySelectorAll("path")
  const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)")
  const durations = new Map([[walk, 800], [dance, 1600]])
  let motion = walk
  let frame
  let previous
  let phase = 0

  function animate(now) {
    const requested = wordmark.matches(":hover, :focus-visible") ? dance : walk
    const duration = requested === motion ? durations.get(motion) : 280
    phase += Math.max(0, now - previous) / duration
    previous = now
    if (phase >= 1) {
      motion = requested
      phase %= 1
    }
    const [person, projection] = projectPose(motion(phase))
    body.setAttribute("d", person)
    shadow.setAttribute("d", projection)
    frame = requestAnimationFrame(animate)
  }

  function update() {
    cancelAnimationFrame(frame)
    if (reducedMotion.matches) {
      logo.replaceWith(image)
      return
    }
    image.replaceWith(logo)
    previous = performance.now()
    frame = requestAnimationFrame(animate)
  }

  logo.setAttribute("aria-hidden", "true")
  reducedMotion.addEventListener("change", update)
  update()
}
