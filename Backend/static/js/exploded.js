// ==================================================================
// Scroll-driven exploded view of StudyBot.
// ------------------------------------------------------------------
// Scrolling separates the robot into its layers -- shell parts loaded
// from the real Deskimon print files, plus representative geometry for
// the electronics.
//
// HONESTY NOTE, and it matters for the project write-up:
// The SHELL parts are real. They're the actual STL files that get
// printed, exported into a shared coordinate frame, so their shapes and
// relative positions are accurate.
//
// The INTERNALS (board, speaker, battery, SD card) are NOT scanned or
// measured models -- no CAD exists for how they sit inside this shell.
// They're simple primitives sized from each component's real datasheet
// dimensions and placed where they plausibly go. They are a diagram,
// not a measurement, and anything labelled `approximate: true` below
// should be described that way rather than presented as a fact.
// ==================================================================
import * as THREE from 'three';
import { STLLoader } from 'three/addons/loaders/STLLoader.js';
import { OrbitControls } from 'three/addons/controls/OrbitControls.js';

const PARTS_URL = '/static/models/neo/';

// ------------------------------------------------------------------
// Printed-part colours, matching the Deskimon Neo scheme: cream head,
// red padded jacket and hood, black headphones.
//
// This is a multi-filament / painted finish, NOT what a single-colour
// print looks like. Shown here because it's the intended final object.
// ------------------------------------------------------------------
export const NEO_COLORS = {
  head_front: 0xe9dfc6,   // cream
  head_back:  0xe4d9bd,   // very slightly deeper, so the seam reads
  body:       0xa8352f,   // red jacket
  hood:       0x962c27,   // hood, a touch darker than the body
  headphones: 0x1b1b1d,   // matte black
  button:     0x1b1b1d,
};

// ------------------------------------------------------------------
// Layout.
//
// Coordinate frame (shared by every exported part, centred on the whole
// assembly): X = left/right, Y = depth with FORWARD being negative,
// Z = height with UP being positive.
//
// `dir` is the direction a piece travels as the model opens, and
// `dist` how far in millimetres at full separation.
// ------------------------------------------------------------------
// Travel distances are deliberately modest. An earlier version pushed
// parts far enough apart that the speaker ended up floating outside the
// shell entirely, which reads as "this component lives outside the
// robot" -- the opposite of what an exploded view should communicate.
//
// The rule now: the SHELL opens up and away, while the INTERNALS barely
// move. The shell is what parts; the electronics stay roughly where they
// actually sit, so at every point in the scroll they still read as being
// inside the machine.
export const SHELL_PARTS = [
  { file: 'headphones.stl', key: 'headphones', dir: [0, 0, 1],     dist: 34 },
  { file: 'button.stl',     key: 'button',     dir: [0, 0, 1],     dist: 40 },
  { file: 'head_front.stl', key: 'head_front', dir: [0, -1, 0.30], dist: 46 },
  { file: 'head_back.stl',  key: 'head_back',  dir: [0, 1, 0.26],  dist: 40 },
  { file: 'hood.stl',       key: 'hood',       dir: [0, 0.35, -1], dist: 26 },
  { file: 'body.stl',       key: 'body',       dir: [0, 0, -1],    dist: 46 },
];

// ------------------------------------------------------------------
// Internal components.
//
// Every position below was CHECKED, not guessed. Each component's
// surface was sampled and tested against the real shell triangles with
// a ray-parity point-in-mesh test; all four are confirmed to sit inside
// the cavity without piercing any printed part, and without overlapping
// each other.
//
// That test is also what caught the previous version's errors:
//   - the board was modelled as a 46mm SQUARE. A 46mm square has
//     corners 32.5mm from centre, but the head cavity is only ~25mm in
//     radius -- so its corners punched out through the head sides and
//     into both ears. The real board is a ROUND 45mm PCB, which fits.
//   - the SD card sat at X=21, straight through the head's side wall.
//
// Measured cavity, for anyone changing these:
//   head, at display height  -> 50.2mm wide, ~22mm of depth behind the board
//   head cavity is open from roughly Y=-8 back to Y=+20 over Z=0..40
//   body is NOT an open cavity -- only a ~12-17mm internal channel,
//   which is why nothing is placed there.
//
// THE SPEAKER GRILLE. A dense raster of the head back (ray per 1.5mm)
// maps a perforated diamond of holes centred at X=-1, Z=17.8 -- the same
// height as the display -- spanning about 29mm wide by 20mm tall. That
// grille is clearly designed for a speaker, so the speaker sits directly
// behind it, sized to fill it.
//
// CORRECTION worth recording: an earlier pass fired single rays through
// the head back, got "no material" at a few points, and concluded there
// was a large rear opening for SD access. Those rays were going straight
// through GRILLE HOLES. There is no rear hatch -- the head back is solid
// apart from the perforations, so the card is reached by separating the
// two printed head halves, not through a port.
//
// `size` is [x, y, z] in mm ([diameter, thickness] for a disc).
// ------------------------------------------------------------------
export const INTERNALS = [
  {
    // Round PCB with the AMOLED bonded to its front face; sits directly
    // behind the head's display aperture (measured at r=22, so the 45mm
    // board is captured behind it rather than falling through).
    key: 'board', label: 'ESP32-S3 board', shape: 'board',
    size: [45, 5], at: [0, -5.13, 16.76], dir: [0, -1, 0.1], dist: 14,
    color: 0x1b4f8f,          // Waveshare boards are blue, not green
    approximate: false,
  },
  {
    // Tucked behind the pin header, on the reverse of the PCB.
    key: 'sd', label: 'microSD card', shape: 'box',
    size: [11, 1.2, 15], at: [0, 0.87, 3.46], dir: [0, 1, -0.15], dist: 20,
    color: 0x26262b, approximate: true,
  },
  {
    key: 'battery', label: 'LiPo battery', shape: 'roundedBox',
    size: [26, 5, 17], at: [0, 4, 26], dir: [0, 1, 0.6], dist: 18,
    color: 0x9aa1a9, approximate: true,
  },
  {
    // Fills the grille and sits against its inner face, firing straight
    // out through the perforations. Collision-checked at 24x5x18.
    key: 'speaker', label: 'Speaker', shape: 'speaker',
    size: [24, 5, 18], at: [0, 16.87, 17.26], dir: [0, 1, -0.12], dist: 24,
    color: 0x18181a, approximate: false,
  },
];

// ------------------------------------------------------------------
// Components on the back of the ESP32-S3 board, laid out from the
// product photo. Coordinates are (dx, dz) in millimetres from the board
// centre, on a 45mm disc -- so nothing may exceed radius 22.5.
// These make the board read as real hardware rather than a blue disc.
// ------------------------------------------------------------------
const BOARD_PARTS = [
  // [dx,  dz,  w,    h,    thick, colour,   label]
  [ -3.5,  3.5, 13,   13,   1.3, 0xc2c7cc, 'ESP32-S3 module (shield can)'],
  // Edge parts are pulled in so their CORNERS stay on the 45mm disc --
  // a rectangle at dx=19 with an 8.5mm height reaches radius 22.7, which
  // would visibly float off the board edge.
  [ 18.0,  0.0,  6.5,  8.5, 3.4, 0xb4bac1, 'USB-C'],
  [ -7.0, 16.5,  6.0,  4.0, 3.0, 0xf0efe9, 'SPK connector'],
  [  6.5, 16.5,  6.0,  4.0, 3.0, 0xf0efe9, 'BAT connector'],
  [ 14.5, 13.0,  2.6,  2.2, 1.0, 0x1e1e20, 'MIC1'],
  [-18.0,  8.0,  3.0,  3.0, 1.6, 0x1c1c1e, 'PWR'],
  [-20.0,  1.5,  2.4,  4.5, 1.4, 0xc0392b, 'switch'],
  [-18.0, -7.0,  3.0,  3.0, 1.6, 0x1c1c1e, 'BOOT'],
  [ 10.0, -8.0,  2.6,  2.6, 1.4, 0x1c1c1e, 'RST'],
  [  9.0,  6.0,  5.5,  5.5, 1.0, 0x141416, 'IC'],
  [ -9.0, -6.0,  6.5,  4.0, 1.0, 0x141416, 'IC'],
  [  1.0, -6.5,  4.0,  4.0, 1.0, 0x141416, 'IC'],
  [  0.0,-16.5, 24.0,  2.6, 2.2, 0x17171a, 'pin header'],
];

function roundedBoxGeometry(w, h, d, r = 1.6) {
  // Cheap approximation of a rounded box: three.js has no primitive for
  // it, and a real one isn't worth the code here. Bevelled extrusion of
  // a rounded rectangle gives soft edges that catch the light properly.
  const shape = new THREE.Shape();
  const x = -w / 2, y = -d / 2;
  shape.moveTo(x + r, y);
  shape.lineTo(x + w - r, y);
  shape.quadraticCurveTo(x + w, y, x + w, y + r);
  shape.lineTo(x + w, y + d - r);
  shape.quadraticCurveTo(x + w, y + d, x + w - r, y + d);
  shape.lineTo(x + r, y + d);
  shape.quadraticCurveTo(x, y + d, x, y + d - r);
  shape.lineTo(x, y + r);
  shape.quadraticCurveTo(x, y, x + r, y);

  const geo = new THREE.ExtrudeGeometry(shape, {
    depth: h, bevelEnabled: true, bevelThickness: 0.35, bevelSize: 0.35, bevelSegments: 2, curveSegments: 6,
  });
  geo.rotateX(-Math.PI / 2);      // extrude along Y (our depth axis)
  geo.translate(0, h / 2, 0);
  geo.center();
  return geo;
}

function makeInternalMesh(spec) {
  const mat = new THREE.MeshStandardMaterial({
    color: spec.color, roughness: 0.48, metalness: 0.22,
  });

  // A speaker is a group, not one primitive: a rounded body with a
  // recessed cone, matching the actual part.
  if (spec.shape === 'speaker') {
    const [w, thick, h] = spec.size;
    const group = new THREE.Group();

    const body = new THREE.Mesh(roundedBoxGeometry(w, thick, h, 2.6), mat);
    group.add(body);

    // Cone face on the back side (+Y), where it fires out of the shell.
    const coneR = Math.min(w, h) * 0.34;
    const cone = new THREE.Mesh(
      new THREE.CylinderGeometry(coneR, coneR * 0.82, 1.2, 24),
      new THREE.MeshStandardMaterial({ color: 0x0d0d0f, roughness: 0.7 })
    );
    cone.position.set(0, thick / 2 + 0.4, 0);
    group.add(cone);

    group.position.set(spec.at[0], spec.at[1], spec.at[2]);
    return group;
  }

  // Full board: round PCB plus the components visible on its back face.
  if (spec.shape === 'board') {
    const [diameter, thickness] = spec.size;
    const group = new THREE.Group();

    // CylinderGeometry's axis is already Y, which is our depth axis, so
    // the disc faces forward with no rotation -- rotating it here would
    // stand the board on edge.
    const pcb = new THREE.Mesh(
      new THREE.CylinderGeometry(diameter / 2, diameter / 2, thickness, 56),
      new THREE.MeshStandardMaterial({ color: spec.color, roughness: 0.42, metalness: 0.12 })
    );
    group.add(pcb);

    // Components mount on the BACK face (+Y). The display is bonded to
    // the front, so everything in the product photo faces the head back.
    const backFace = thickness / 2;
    for (const [dx, dz, w, h, t, colour] of BOARD_PARTS) {
      const part = new THREE.Mesh(
        roundedBoxGeometry(w, t, h, Math.min(0.5, Math.min(w, h) / 4)),
        new THREE.MeshStandardMaterial({
          color: colour,
          roughness: colour > 0xaaaaaa ? 0.32 : 0.55,   // metal shells read shinier than plastic
          metalness: colour > 0xaaaaaa ? 0.65 : 0.15,
        })
      );
      part.position.set(dx, backFace + t / 2, dz);
      group.add(part);
    }

    // Gold pin strip along the header
    const pins = new THREE.Mesh(
      roundedBoxGeometry(23, 0.8, 1.1, 0.3),
      new THREE.MeshStandardMaterial({ color: 0xd8b44a, roughness: 0.3, metalness: 0.8 })
    );
    pins.position.set(0, backFace + 2.4, -16.5);
    group.add(pins);

    group.position.set(spec.at[0], spec.at[1], spec.at[2]);
    return group;
  }

  let geo;
  if (spec.shape === 'disc') {
    const [diameter, thickness] = spec.size;
    geo = new THREE.CylinderGeometry(diameter / 2, diameter / 2, thickness, 48);
  } else if (spec.shape === 'cylinder') {
    const [radius, height] = spec.size;
    geo = new THREE.CylinderGeometry(radius, radius, height, 28);
    geo.rotateX(Math.PI / 2);
  } else if (spec.shape === 'roundedBox') {
    geo = roundedBoxGeometry(spec.size[0], spec.size[1], spec.size[2]);
  } else {
    geo = new THREE.BoxGeometry(spec.size[0], spec.size[1], spec.size[2]);
  }
  const mesh = new THREE.Mesh(geo, mat);
  mesh.position.set(spec.at[0], spec.at[1], spec.at[2]);
  return mesh;
}

export async function mountExplodedView({
  container,
  eyeCanvas = null,
  onProgress = null,
  onReady = null,
  onError = null,
} = {}) {
  if (!container) throw new Error('mountExplodedView: container is required');

  const scene = new THREE.Scene();
  const camera = new THREE.PerspectiveCamera(34, 1, 1, 6000);

  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
  renderer.setSize(container.clientWidth, container.clientHeight || container.clientWidth);
  container.appendChild(renderer.domElement);

  scene.add(new THREE.AmbientLight(0xffffff, 0.72));
  const key = new THREE.DirectionalLight(0xffffff, 1.0);
  key.position.set(70, 100, 120); scene.add(key);
  const fill = new THREE.DirectionalLight(0xcfdcff, 0.42);
  fill.position.set(-100, 40, -60); scene.add(fill);
  const rim = new THREE.DirectionalLight(0xffe6bf, 0.32);
  rim.position.set(0, -60, -120); scene.add(rim);

  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enableDamping = true;
  controls.enablePan = false;
  controls.enableZoom = false;   // the page owns the scroll wheel here
  controls.autoRotate = false;
  controls.minDistance = 120;
  controls.maxDistance = 900;

  // group holds everything; rotated once to convert Z-up STL to Y-up three.js
  const group = new THREE.Group();
  group.rotation.x = -Math.PI / 2;
  scene.add(group);

  const pieces = [];   // { key, mesh, home, dir, dist, label }

  // ---- face screen (same measured placement as the main viewer) ----
  let eyeTexture = null;
  if (eyeCanvas) {
    eyeTexture = new THREE.CanvasTexture(eyeCanvas);
    eyeTexture.colorSpace = THREE.SRGBColorSpace;
    eyeTexture.generateMipmaps = false;          // NPOT + per-frame updates -> would render black
    eyeTexture.minFilter = THREE.LinearFilter;
    eyeTexture.magFilter = THREE.LinearFilter;

    const screen = new THREE.Mesh(
      new THREE.CircleGeometry(21, 48),
      new THREE.MeshBasicMaterial({ map: eyeTexture })
    );
    screen.rotation.x = Math.PI / 2;
    // Neo frame: the display aperture was re-measured on Neo's head
    // front (identical part to Poko's, but the assembly centres
    // differently, so every coordinate shifts by (0, -2.13, -0.54)).
    screen.position.set(0, -11.58, 16.79);
    group.add(screen);
    // Travels with the board, not the head front, so the face stays
    // attached to the electronics it actually belongs to.
    pieces.push({
      key: 'screen', mesh: screen, home: screen.position.clone(),
      dir: new THREE.Vector3(0, -1, 0.1).normalize(), dist: 14, label: 'AMOLED display',
    });
  }

  // ---- internals ----
  for (const spec of INTERNALS) {
    const mesh = makeInternalMesh(spec);
    group.add(mesh);
    pieces.push({
      key: spec.key, mesh, home: mesh.position.clone(),
      dir: new THREE.Vector3(...spec.dir).normalize(), dist: spec.dist, label: spec.label,
    });
  }

  // ---- shell parts ----
  const loader = new STLLoader();
  // One material per part, so each printed piece can carry its own
  // colour instead of everything sharing one off-white.
  const shellMaterials = Object.fromEntries(
    Object.entries(NEO_COLORS).map(([key, color]) => [key, new THREE.MeshStandardMaterial({
      color,
      // Black plastic reads best slightly glossier; the cream and red
      // padded parts are matte, like a printed/painted finish.
      roughness: key === 'headphones' || key === 'button' ? 0.42 : 0.62,
      metalness: 0.03,
    })])
  );

  let loaded = 0;
  await Promise.all(SHELL_PARTS.map(part => new Promise((resolve) => {
    loader.load(
      PARTS_URL + part.file,
      (geometry) => {
        // Parts were exported already centred in the shared assembly
        // frame, so they must NOT be re-centred individually here --
        // doing that would stack every piece at the origin.
        const mesh = new THREE.Mesh(
          geometry,
          shellMaterials[part.key] || new THREE.MeshStandardMaterial({ color: 0xe9dfc6, roughness: 0.6 })
        );
        group.add(mesh);
        pieces.push({
          key: part.key, mesh, home: new THREE.Vector3(0, 0, 0),
          dir: new THREE.Vector3(...part.dir).normalize(), dist: part.dist, label: part.key,
        });
        loaded++;
        if (onProgress) onProgress(loaded / SHELL_PARTS.length);
        resolve();
      },
      undefined,
      (err) => {
        console.error('Failed to load shell part', part.file, err);
        if (onError) onError(err, part.file);
        loaded++;
        resolve();
      }
    );
  })));

  // ------------------------------------------------------------------
  // Framing.
  //
  // Assembled, the robot is ~99mm tall; fully separated the pieces span
  // ~194mm vertically (verified against the same layout numbers above).
  // A single fixed camera distance can't flatter both -- close enough to
  // fill the frame when assembled clips the ends when open.
  //
  // So the camera dollies back as it opens. OrbitControls still owns the
  // viewing ANGLE (dragging works normally); this only rescales the
  // distance along whatever direction the user has chosen.
  // ------------------------------------------------------------------
  const BASE_DIST = 250;      // assembled: fills the frame
  const OPEN_DIST = 300;      // opened: the spread is only ~93mm now, so a
                              // gentle pull-back is enough. Pushing this
                              // further just shrinks the robot for no reason.

  camera.position.set(0.52, 0.33, 0.79).multiplyScalar(BASE_DIST);
  camera.lookAt(0, 0, 0);
  controls.target.set(0, 0, 0);
  controls.minDistance = BASE_DIST * 0.6;
  controls.maxDistance = OPEN_DIST * 1.4;
  controls.update();

  const _camDir = new THREE.Vector3();

  let explode = 0;          // 0 = assembled, 1 = fully separated
  let targetExplode = 0;

  function setExplode(t) {
    targetExplode = Math.max(0, Math.min(1, t));
  }

  function resize() {
    const w = container.clientWidth;
    const h = container.clientHeight || w;
    if (!w || !h) return;
    camera.aspect = w / h;
    camera.updateProjectionMatrix();
    renderer.setSize(w, h);
  }
  resize();
  window.addEventListener('resize', resize);

  // Screen-space positions of each piece, so HTML callout labels can be
  // pinned to real 3D points instead of guessed CSS offsets.
  const projected = new THREE.Vector3();
  function screenPositionOf(key) {
    const piece = pieces.find(p => p.key === key);
    if (!piece) return null;
    piece.mesh.getWorldPosition(projected);
    // A shell part's own origin is the assembly centre, so its world
    // position isn't where it visually sits. Use its geometry's bounding
    // sphere centre instead, which is where the mesh actually appears.
    if (piece.mesh.geometry && piece.mesh.geometry.boundingSphere) {
      projected.copy(piece.mesh.geometry.boundingSphere.center);
      piece.mesh.localToWorld(projected);
    }
    projected.project(camera);
    if (projected.z > 1) return null;   // behind the camera
    const rect = renderer.domElement.getBoundingClientRect();
    return {
      x: (projected.x * 0.5 + 0.5) * rect.width,
      y: (-projected.y * 0.5 + 0.5) * rect.height,
    };
  }

  pieces.forEach(p => { if (p.mesh.geometry) p.mesh.geometry.computeBoundingSphere(); });

  let onFrame = null;
  (function animate() {
    requestAnimationFrame(animate);
    // Ease toward the scroll target rather than snapping to it -- makes
    // fast scrolling feel like the model has weight instead of teleporting.
    explode += (targetExplode - explode) * 0.12;
    for (const p of pieces) {
      p.mesh.position.set(
        p.home.x + p.dir.x * p.dist * explode,
        p.home.y + p.dir.y * p.dist * explode,
        p.home.z + p.dir.z * p.dist * explode
      );
    }
    // Rescale camera distance for the current explode amount, preserving
    // whatever direction the user has dragged to.
    _camDir.copy(camera.position).sub(controls.target);
    const len = _camDir.length();
    if (len > 0.001) {
      const wanted = BASE_DIST + (OPEN_DIST - BASE_DIST) * explode;
      camera.position.copy(controls.target).addScaledVector(_camDir.divideScalar(len), wanted);
    }

    controls.update();
    if (eyeTexture) eyeTexture.needsUpdate = true;
    renderer.render(scene, camera);
    if (onFrame) onFrame(explode);
  })();

  if (onReady) onReady();

  return {
    setExplode,
    getExplode: () => explode,
    screenPositionOf,
    setSpin: (on) => { controls.autoRotate = on; },
    onFrame: (fn) => { onFrame = fn; },
    pieces, scene, camera, renderer, controls, group, resize,
  };
}
