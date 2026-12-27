//! Certificado de este cliente (uno para todos los hosts) y el de cada host vinculado.

use std::{
    fs, io,
    path::{Path, PathBuf},
    sync::Mutex,
};

use moonlight_common::crypto::{Certificate, PrivateKey, rustcrypto};
use pem::Pem;

use crate::{Failure, PROVIDER};

static CLIENT_LOCK: Mutex<()> = Mutex::new(());

fn host_file(dir: &Path, address: &str, port: u16) -> PathBuf {
    // Codificación inyectiva: dos direcciones distintas nunca comparten archivo.
    let mut name = String::new();
    for b in address.to_ascii_lowercase().bytes() {
        if b.is_ascii_alphanumeric() || b == b'.' || b == b'-' {
            name.push(b as char);
        } else {
            name.push_str(&format!("%{b:02x}"));
        }
    }
    dir.join("hosts").join(format!("{name}_{port}.pem"))
}

fn read_pem(path: &Path) -> io::Result<Option<Pem>> {
    match fs::read(path) {
        Ok(data) => pem::parse(data)
            .map(Some)
            .map_err(|err| io::Error::new(io::ErrorKind::InvalidData, err)),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(err) => Err(err),
    }
}

fn write_pem(path: &Path, pem: &Pem) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let tmp = path.with_extension("tmp");
    fs::write(&tmp, pem.to_string())?;
    fs::rename(&tmp, path)
}

fn storage(err: io::Error) -> Failure {
    Failure::detail("Error.Storage", err)
}

/// Lee la identidad del cliente y la crea la primera vez.
pub fn client(dir: &Path) -> Result<(Certificate, PrivateKey), Failure> {
    let _guard = CLIENT_LOCK.lock().unwrap_or_else(|e| e.into_inner());

    let cert_path = dir.join("client_cert.pem");
    let key_path = dir.join("client_key.pem");

    if let (Some(cert), Some(key)) = (
        read_pem(&cert_path).map_err(storage)?,
        read_pem(&key_path).map_err(storage)?,
    ) {
        return Ok((
            Certificate {
                der: cert.into_contents().into(),
            },
            PrivateKey {
                der: key.into_contents().into(),
            },
        ));
    }

    let (cert, key) = rustcrypto::NO_TLS_CRYPTO_PROVIDER
        .certificate_provider
        .generate_new_client_certificate()?;
    write_pem(&key_path, &Pem::from(key.clone())).map_err(storage)?;
    write_pem(&cert_path, &Pem::from(cert.clone())).map_err(storage)?;
    Ok((cert, key))
}

pub fn host(dir: &Path, address: &str, port: u16) -> Result<Option<Certificate>, Failure> {
    Ok(read_pem(&host_file(dir, address, port))
        .map_err(storage)?
        .map(|pem| Certificate {
            der: pem.into_contents().into(),
        }))
}

pub fn save_host(dir: &Path, address: &str, port: u16, cert: Certificate) -> Result<(), Failure> {
    write_pem(&host_file(dir, address, port), &Pem::from(cert)).map_err(storage)
}

pub fn is_paired(dir: &Path, address: &str, port: u16) -> bool {
    host_file(dir, address, port).is_file()
}

pub fn random_pin() -> Option<[u8; 4]> {
    let mut pin = [0u8; 4];
    for digit in &mut pin {
        // Se descartan los valores que sesgarían el módulo.
        loop {
            let mut byte = [0u8; 1];
            PROVIDER.random_provider.random_bytes(&mut byte).ok()?;
            if byte[0] < 250 {
                *digit = byte[0] % 10;
                break;
            }
        }
    }
    Some(pin)
}
