import { ChangeEvent, useCallback, useEffect, useRef, useState } from 'react';
import { useTranslation } from 'react-i18next';
import { api, FirmwareImage } from '../api/client';
import { errorText } from '../lib/errors';
import { formatBytes, formatDate } from '../lib/recordings';

// The recorders the firmware is built for, by their build environment (esp32/platformio.ini).
const BOARDS: Record<string, string> = {
  'reterminal-sticky': 'reTerminal Sticky',
  'esp32-s3-epaper-397': 'Waveshare ESP32-S3 ePaper 3.97″',
  'esp32-c6-epaper-154': 'Waveshare ESP32-C6 ePaper 1.54″',
};

const boardName = (board: string) => BOARDS[board] ?? board;

// FirmwareSettings lets administrators upload the firmware the recorders install over
// Wi-Fi: one image per board, which replaces the previous one.
export function FirmwareSettings() {
  const { t } = useTranslation();
  const input = useRef<HTMLInputElement>(null);
  const [images, setImages] = useState<FirmwareImage[] | null>(null);
  const [board, setBoard] = useState('');
  const [version, setVersion] = useState('');
  const [progress, setProgress] = useState<number | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [done, setDone] = useState<FirmwareImage | null>(null);

  const load = useCallback(async () => {
    try {
      setImages(await api.firmware());
    } catch (err) {
      setError(errorText(err, t));
    }
  }, [t]);

  useEffect(() => {
    void load();
  }, [load]);

  async function upload(e: ChangeEvent<HTMLInputElement>) {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;
    setError(null);
    setDone(null);
    setProgress(0);
    try {
      setDone(await api.uploadFirmware(file, { board, version: version.trim() }, setProgress));
      setVersion('');
      await load();
    } catch (err) {
      setError(errorText(err, t));
    } finally {
      setProgress(null);
    }
  }

  async function remove(img: FirmwareImage) {
    if (!window.confirm(t('firmware.deleteConfirm', { board: boardName(img.board), version: img.version }))) return;
    setError(null);
    setDone(null);
    try {
      await api.deleteFirmware(img.board);
      await load();
    } catch (err) {
      setError(errorText(err, t));
    }
  }

  const busy = progress !== null;

  return (
    <>
      <section className="card">
        <h2 className="card-title">{t('firmware.title')}</h2>
        <p className="muted">{t('firmware.hint')}</p>
        {images === null ? (
          <p className="muted">{t('common.loading')}</p>
        ) : images.length === 0 ? (
          <p className="muted">{t('firmware.none')}</p>
        ) : (
          <ul className="user-list">
            {images.map((img) => (
              <li key={img.board} className="user-row">
                <div className="user-head">
                  <div className="user-main">
                    <span className="user-email">{boardName(img.board)}</span>
                    <span className="user-badges">
                      <span className="role-pill">{img.version}</span>
                    </span>
                    <span className="muted user-meta">
                      {t('firmware.meta', {
                        size: formatBytes(img.size),
                        date: formatDate(img.uploadedAt, { dateStyle: 'medium', timeStyle: 'short' }),
                        file: img.fileName || img.board,
                      })}
                    </span>
                    <span className="muted user-meta">
                      <code>SHA-256 {img.sha256.slice(0, 16)}…</code>
                    </span>
                  </div>
                  <div className="user-actions">
                    <button type="button" className="small-button danger" disabled={busy} onClick={() => remove(img)}>
                      {t('common.delete')}
                    </button>
                  </div>
                </div>
              </li>
            ))}
          </ul>
        )}
      </section>
      <section className="card">
        <h2 className="card-title">{t('firmware.upload.title')}</h2>
        <p className="muted">{t('firmware.upload.hint')}</p>
        <div className="form">
          <div className="form-grid">
            <label>
              {t('firmware.upload.board')}
              <select value={board} onChange={(e) => setBoard(e.target.value)} disabled={busy}>
                <option value="">{t('firmware.upload.fromFile')}</option>
                {Object.entries(BOARDS).map(([id, name]) => (
                  <option key={id} value={id}>
                    {name}
                  </option>
                ))}
              </select>
            </label>
            <label>
              {t('firmware.upload.version')}
              <input
                value={version}
                placeholder={t('firmware.upload.fromFile')}
                onChange={(e) => setVersion(e.target.value)}
                disabled={busy}
              />
            </label>
          </div>
          <input ref={input} type="file" accept=".bin,application/octet-stream" hidden onChange={upload} />
          <div className="button-row">
            <button type="button" className="primary-button" disabled={busy} onClick={() => input.current?.click()}>
              {busy ? t('firmware.upload.running', { percent: Math.round((progress ?? 0) * 100) }) : t('firmware.upload.button')}
            </button>
          </div>
        </div>
        {error && <p className="error">{error}</p>}
        {done && <p className="success">{t('firmware.upload.done', { board: boardName(done.board), version: done.version })}</p>}
      </section>
    </>
  );
}
