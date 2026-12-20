// Draws the countdown shown on the robot's round AMOLED display.
function drawStudyBotTimer(ctx, { seconds, total, label = 'FOCUS', paused = false, menu = false }) {
  const center = 233;
  const fraction = Math.min(1, Math.max(0, seconds / total));
  const amber = '#f59e23';
  const time = Math.max(0, Math.ceil(seconds));
  const clock = String(Math.floor(time / 60)).padStart(2, '0') + ':' + String(time % 60).padStart(2, '0');

  ctx.fillStyle = '#000';
  ctx.fillRect(0, 0, 466, 466);
  ctx.lineWidth = 32;
  ctx.lineCap = 'round';
  ctx.beginPath();
  ctx.arc(center, center, 178, 0, Math.PI * 2);
  ctx.strokeStyle = '#262421';
  ctx.stroke();

  if (fraction > 0) {
    ctx.beginPath();
    ctx.arc(center, center, 178, -Math.PI / 2, -Math.PI / 2 + Math.PI * 2 * fraction);
    ctx.strokeStyle = amber;
    ctx.stroke();
  }

  function text(value, y, font, color, maxWidth = 265) {
    ctx.textAlign = 'center';
    ctx.textBaseline = 'alphabetic';
    ctx.font = font + ' StudyBotTimer, Inter, sans-serif';
    ctx.fillStyle = color;
    ctx.fillText(value, center, y, maxWidth);
  }

  if (menu) {
    ctx.beginPath();
    ctx.roundRect(110, 130, 246, 206, 27);
    ctx.fillStyle = '#151413';
    ctx.fill();
    text(clock, 166, '400 26px', '#fff');
    ctx.beginPath();
    ctx.roundRect(126, 184, 214, 60, 30);
    ctx.fillStyle = '#422f15';
    ctx.fill();
    text(paused ? 'Resume' : 'Pause', 222, '400 22px', amber);
    ctx.beginPath();
    ctx.roundRect(126, 259, 214, 60, 30);
    ctx.fillStyle = '#37191f';
    ctx.fill();
    text('Turn off', 297, '400 22px', '#fa6f85');
  } else {
    text(Math.floor(total / 60) + ' MIN', 172, '600 30px', '#96918a');
    text(clock, 260, '700 98px', '#fff');
    text(paused ? 'PAUSED' : label, 325, '600 30px', amber);
  }
}
