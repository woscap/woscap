// Soft rate control for modes 1 and 2. A step change alters most coefficients, so
// on a still picture it costs nearly a whole frame. Motion is therefore measured on
// the input, and the step is held while little of the picture moves.
enum { SAMPLE = 64, ROWS = 16, SETTLE = 8, SPACING = 4 };
static const float QUIET = 0.25f; // Share of sampled luma that may change in a quiet frame.
static const float FINEST = 4.f;  // Smallest step reached by refining a still picture.
static const float BURST = 2.f;   // Largest planned frame, as a multiple of the target.
static struct {
    uint8_t *seen;
    int calm, credits, target;
    float density, full, last, refined, motion_step;
    double credit;
} rate;

// Compares every 16th luma row with the preceding picture.
static float motion(const uint8_t *luma)
{
    int changed = 0, total = 0;
    if (!rate.seen) {
        rate.seen = calloc(height / ROWS + 1, width);
        assert(rate.seen);
    }
    for (int y = ROWS / 2; y < height; y += ROWS) {
        const uint8_t *a = luma + y * width;
        uint8_t *b = rate.seen + y / ROWS * width;
        for (int x = 0; x + SAMPLE <= width; x += SAMPLE, total++)
            if (memcmp(a + x, b + x, SAMPLE)) {
                memcpy(b + x, a + x, SAMPLE);
                changed++;
            }
    }
    return total ? (float)changed / total : 1;
}

static float adjust(float step, float ratio)
{
    return fminf(256, fmaxf(1, step * powf(fmaxf(0.4f, fminf(2.f, ratio)), 0.30f)));
}

// Chooses the step for the next picture before it is quantized.
static float rate_begin(float step, float moved)
{
    if (moved >= QUIET) {
        // Motion after a refined still. Coarsen now instead of after a large frame.
        if (rate.calm >= SETTLE && moved * rate.full > BURST * rate.target)
            step = fminf(256, step * powf(rate.full / (BURST * rate.target), 1.1f));
        if (rate.calm >= SETTLE)
            step = fmaxf(step, rate.motion_step);
        rate.calm = 0;
        return step;
    }
    rate.calm++;
    if (rate.calm == 1)
        rate.refined = 0;
    if (rate.calm >= SETTLE && rate.calm % SPACING == 0 && step > FINEST &&
        moved * rate.full < 0.4f * rate.target && rate.refined < 0.85f * BURST * rate.target)
        step = fmaxf(FINEST, step * 0.85f);
    return step;
}

// sent and all are the cost proxies of the transmitted tiles and the whole picture.
static float rate_end(float step, float used, float moved, unsigned bytes, unsigned sent, unsigned all)
{
    int same = used == rate.last;
    rate.last = used;
    if (sent > all / 20) {
        float density = (float)bytes / sent;
        rate.density = rate.density ? 0.7f * rate.density + 0.3f * density : density;
    }
    rate.full = rate.density * all;
    if (moved < QUIET) {
        if (!same)
            rate.refined = bytes;
        else if (bytes > (unsigned)rate.target)
            return adjust(step, (float)bytes / rate.target);
        // Repeated pictures of 30 fps content leave their unused bytes to the next one.
        rate.credit += bytes;
        rate.credits++;
        return step;
    }
    double total = bytes;
    int n = 1;
    if (rate.credits <= SPACING) {
        total += rate.credit;
        n += rate.credits;
    }
    rate.credit = rate.credits = 0;
    step = adjust(step, total / n / rate.target);
    rate.motion_step = rate.motion_step ? 0.8f * rate.motion_step + 0.2f * step : step;
    return step;
}
