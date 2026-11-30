use std::error::Error;
use std::ffi::CStr;
use std::fmt;

use std::os::raw::{c_char, c_int};

#[repr(C)]
pub struct CError {
    code: c_int,
    error_str: [c_char; 1024],
}

pub enum CErrorCode {
    NoError,
    GenericError,
    UInputNotAccessible,
}

impl CError {
    pub fn new() -> Self {
        Self {
            code: 0,
            error_str: [0; 1024],
        }
    }

    pub fn from_message(msg: &str) -> Self {
        let mut err = Self::new();
        err.code = 1;
        let bytes = msg.as_bytes();
        let len = bytes.len().min(err.error_str.len() - 1);
        for (dst, &src) in err.error_str.iter_mut().take(len).zip(bytes.iter()) {
            *dst = src as c_char;
        }
        err
    }

    pub fn is_err(&self) -> bool {
        self.code != 0
    }

    pub fn code(&self) -> i32 {
        self.code as i32
    }

    pub fn to_enum(&self) -> CErrorCode {
        match self.code {
            0 => CErrorCode::NoError,
            101 => CErrorCode::UInputNotAccessible,
            _ => CErrorCode::GenericError,
        }
    }
}

impl fmt::Display for CError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "CError: code: {} message: {}", self.code, unsafe {
            CStr::from_ptr(self.error_str.as_ptr()).to_string_lossy()
        })
    }
}

impl fmt::Debug for CError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        fmt::Display::fmt(self, f)
    }
}

impl Error for CError {}
