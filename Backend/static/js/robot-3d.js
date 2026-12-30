// ==================================================================
// Shared three.js viewer for the Poko shell.
// ------------------------------------------------------------------
// Extracted out of index.html so the homepage and the "Inside StudyBot"
// page can both mount a viewer without duplicating the loader, the
// lighting rig, or (most importantly) the hard-won face-screen
// placement numbers below.
//
// Loaded as an ES module; callers do:
//     import { mountRobot3D } from '/static/js/robot-3d.js';
//     const viewer = await mountRobot3D({ container, eyeCanvas });
// ==================================================================
import * as THREE from 'three';
import { STLLoader } from 'three/addons/loaders/STLLoader.js';
import { OrbitControls } from 'three/addons/controls/OrbitControls.js';

// ------------------------------------------------------------------
// Face screen placement -- measured, not guessed.
//
// "Head Front - Deskimon.stl" is not a solid face: it has a real
// circular cutout for the display. These numbers come from reading the
// STL's triangles directly (numpy-stl): every vertex within 1mm of the
// front-most plane, converted to a radius from the part's centre axis.
// There's a hard gap below r=22 -- no geometry at all inside that
// radius -- which is the hole. Its rim sits at r=22.0-23.5mm, centred
// at (x,z) = (-0.05, -0.06), i.e. dead centre of the part.
//
// In this STL's coordinate frame, model-FORWARD is negative Y (the
// hole's rim is at the most-negative Y in the part). Getting that sign
// backwards is what once put the bezel in front of the screen and
// hid the eyes entirely behind a flat dark disc.
// ------------------------------------------------------------------
// NOTE: these are in the DESKIMON NEO assembly frame. Neo uses the same
// printed head as Poko, but the whole assembly centres differently, so
// every coordinate shifts by (0, -2.13, -0.54) relative to the earlier
// Poko numbers. The aperture itself was re-measured on Neo's own export
// to confirm: rim radius 23.3mm, centred at Z=16.79, front face Y=-11.35.
export const FACE_SCREEN_RADIUS = 21;      // just inside the measured rim
export const FACE_SCREEN_LOCAL_Y = -11.58; // just proud of the front rim
export const FACE_SCREEN_LOCAL_Z = 16.79;  // the aperture's measured centre

const PARTS_URL = '/static/models/neo/';

// Deskimon Neo colour scheme: cream head, red padded jacket and hood,
// matte black headphones. `matte: false` marks the glossier black parts.
const NEO_PARTS = [
  { file: 'head_front.stl', color: 0xe9dfc6 },
  { file: 'head_back.stl',  color: 0xe4d9bd },
  { file: 'body.stl',       color: 0xa8352f },
  { file: 'hood.stl',       color: 0x962c27 },
  { file: 'headphones.stl', color: 0x1b1b1d, matte: false },
  { file: 'button.stl',     color: 0x1b1b1d, matte: false },
];

export async function mountRobot3D({
  container,
  eyeCanvas = null,
  autoRotate = true,
  autoRotateSpeed = 2.2,
  enableZoom = true,
  // (shell colours now come from NEO_PARTS -- kept out of the options
  // so a caller can't accidentally flatten the model to one colour)
  onLoad = null,
  onError = null,
} = {}) {
  if (!container) throw new Error('mountRobot3D: container is required');

  const scene = new THREE.Scene();
  const camera = new THREE.PerspectiveCamera(35, 1, 1, 5000);

  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
  renderer.setSize(container.clientWidth, container.clientHeight || container.clientWidth);
  container.appendChild(renderer.domElement);

  scene.add(new THREE.AmbientLight(0xffffff, 0.78));
  const key = new THREE.DirectionalLight(0xffffff, 1.05);
  key.position.set(60, 90, 110);
  scene.add(key);
  const fill = new THREE.DirectionalLight(0xbfd0ff, 0.45);
  fill.position.set(-90, 40, -60);
  scene.add(fill);
  const rim = new THREE.DirectionalLight(0xffe9c9, 0.35);
  rim.position.set(0, -40, -120);
  scene.add(rim);

  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enableDamping = true;
  controls.autoRotate = autoRotate;
  controls.autoRotateSpeed = autoRotateSpeed;
  controls.enablePan = false;
  controls.enableZoom = enableZoom;
  controls.minDistance = 60;
  controls.maxDistance = 600;

  const group = new THREE.Group();
  scene.add(group);

  // ---- face screen ----
  let eyeTexture = null;
  if (eyeCanvas) {
    eyeTexture = new THREE.CanvasTexture(eyeCanvas);
    eyeTexture.colorSpace = THREE.SRGBColorSpace;
    // The eye canvas is 466x466 (not a power of two) AND its contents
    // change every frame. With three.js's default mipmapped filtering
    // that combination renders as a solid black square in WebGL -- a
    // known gotcha for dynamic CanvasTextures. Mipmaps buy nothing here
    // anyway: the plane never shrinks far enough to need them.
    eyeTexture.generateMipmaps = false;
    eyeTexture.minFilter = THREE.LinearFilter;
    eyeTexture.magFilter = THREE.LinearFilter;

    // Bezel sits BEHIND the screen: +Y is into the head, since forward
    // is -Y in this frame (see the placement comment above).
    const bezel = new THREE.Mesh(
      new THREE.CircleGeometry(FACE_SCREEN_RADIUS + 2.5, 48),
      new THREE.MeshStandardMaterial({ color: 0x1c1c1e, roughness: 0.6 })
    );
    bezel.position.set(0, FACE_SCREEN_LOCAL_Y + 0.3, FACE_SCREEN_LOCAL_Z);
    bezel.rotation.x = Math.PI / 2;
    group.add(bezel);

    const faceScreen = new THREE.Mesh(
      new THREE.CircleGeometry(FACE_SCREEN_RADIUS, 48),
      // Unlit: it's an emissive display, not a surface catching room light.
      new THREE.MeshBasicMaterial({ map: eyeTexture })
    );
    // +90 here cancels the group's -90 upright correction (applied once
    // the STL loads), keeping this plane facing model-forward.
    faceScreen.rotation.x = Math.PI / 2;
    faceScreen.position.set(0, FACE_SCREEN_LOCAL_Y, FACE_SCREEN_LOCAL_Z);
    group.add(faceScreen);
  }

  // ---- shell ----
  // Loaded as separate parts rather than one merged STL, because Neo is
  // multi-coloured: cream head, red jacket, black headphones. A single
  // combined mesh can only carry one material.
  //
  // Each part was exported already centred in the shared Neo assembly
  // frame, so they must NOT be individually re-centred -- doing that
  // would pile every piece onto the origin.
  const loader = new STLLoader();
  await Promise.all(NEO_PARTS.map(part => new Promise((resolve) => {
    loader.load(
      PARTS_URL + part.file,
      (geometry) => {
        group.add(new THREE.Mesh(geometry, new THREE.MeshStandardMaterial({
          color: part.color,
          roughness: part.matte === false ? 0.42 : 0.62,
          metalness: 0.03,
        })));
        resolve();
      },
      undefined,
      (err) => {
        console.error('Failed to load Neo part', part.file, err);
        if (onError) onError(err);
        resolve();
      }
    );
  })));

  // STL files are Z-up (slicer convention); three.js is Y-up.
  group.rotation.x = -Math.PI / 2;

  // Neo's overall envelope is about 73 x 71 x 100 mm.
  const dist = 100 * 2.1;
  camera.position.set(dist * 0.45, dist * 0.42, dist * 0.9);
  camera.lookAt(0, 0, 0);
  controls.target.set(0, 0, 0);
  controls.update();

  if (onLoad) onLoad();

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

  studybotMotion.animate(() => {
    controls.update();
    if (eyeTexture) eyeTexture.needsUpdate = true;
    renderer.render(scene, camera);
  }, reduced => {
    if (!reduced) resize();
  });

  return { scene, camera, renderer, controls, group, eyeTexture, resize };
}
